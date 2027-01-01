/* @os01-test
 * id: test_input_route
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: input-route
 * framework: none
 * scenarios: [gui.input.route]
 */
/*
 * test_input_route.c — the exclusive physical-input lease
 *
 * GUI-2 plan Task 3.  The route owns the physical key state, decides
 * which reader may consume the PS/2 bytes, and publishes whole
 * sequences either to the legacy NORMAL path or to the leased ACTIVE
 * path.  The lease is exclusive: while it is live, the owner's file
 * reads the ACTIVE queue and every other file on the device is shut
 * out with EBUSY / POLLERR.
 *
 * The fixture host-compiles the REAL kernel/driver/input_route.c and
 * kernel/driver/input_ps2.c and links them against the recording
 * runtime in hosttests/mock/input_route_test_runtime.{c,h}.  The
 * recording runtime exists because the route's contract is a lock
 * ORDER and an atomic "authorize + dequeue + register waiter" window:
 * a no-op mock spinlock cannot show either, so the runtime records
 * every acquisition with its nesting depth and the assertions look at
 * the recorded order.
 */

#include <test_framework.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <log/log.h>
#include <driver/input_route.h>
#include <driver/input_ps2.h>
#include <uapi/mouse.h>

/* ── Fixture helpers ─────────────────────────────────────────── */

static int view_token;                 /* the weak view identity */
static const void *view(void) { return &view_token; }

/* The opened route files, so every test starts from a clean pool and
 * the address-reuse case is deterministic. */
#define TRACKED_MAX 32
static file_t *tracked[TRACKED_MAX];
static int     tracked_count;

static file_t *route_open(input_device_t device)
{
    file_t *f = NULL;
    if (input_route_open(device, &f) != 0)
        return NULL;
    if (tracked_count < TRACKED_MAX)
        tracked[tracked_count++] = f;
    return f;
}

static void route_forget(file_t *f)
{
    int i;
    for (i = 0; i < tracked_count; i++) {
        if (tracked[i] == f) {
            tracked[i] = tracked[--tracked_count];
            return;
        }
    }
}

/* Drop one reference; the file is forgotten once it is really gone. */
static void route_close(file_t *f)
{
    if (!f)
        return;
    file_put(f);
    if (f->refcount == 0)
        route_forget(f);
}

static void route_reset(void)
{
    int i;
    for (i = 0; i < tracked_count; i++) {
        while (tracked[i]->refcount > 0)
            file_put(tracked[i]);
    }
    tracked_count = 0;

    input_route_init();
    input_route_set_normal_sinks(&input_route_test_kbd_sink,
                                 &input_route_test_mouse_sink);
    input_route_test_normal_reset();
    input_route_test_trace_reset();
    input_route_test_set_release_hook(input_route_release_file);
    input_route_test_set_poll_wait_hook(NULL);
    input_route_test_wake_reset();
    input_route_test_warn_reset();
}

static void feed(const uint8_t *bytes, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) input_route_keyboard_byte(bytes[i]);
}

static void feed1(uint8_t byte)
{
    input_route_keyboard_byte(byte);
}

/* The publish injected at the check-empty → register-waiter boundary. */
static void feed_hook_publish(void)
{
    input_route_keyboard_byte(0x1E);
}

/* The read result is returned VERBATIM: a positive value is the byte
 * count, 0 is "no bytes" and a NEGATIVE value is the errno the route
 * refused with (-EAGAIN "nothing yet", -EBUSY "not the owner",
 * -EOVERFLOW "the stream was lost").  Collapsing the errno to 0 would
 * make every "the route refused" assertion vacuous. */
static int64_t drain_bytes(file_t *f, uint8_t *buf, size_t size)
{
    int64_t rc;
    memset(buf, 0, size);
    rc = input_route_read(f, 0, size, buf);
    return rc;
}

static size_t drain_events(file_t *f, mouse_event_t *buf, size_t max)
{
    int rc;
    memset(buf, 0, max * sizeof(mouse_event_t));
    rc = input_route_read(f, 0, max * sizeof(mouse_event_t), buf);
    return rc > 0 ? (size_t)rc / sizeof(mouse_event_t) : 0;
}

/* ── Before the lease the device is NORMAL ───────────────────── */

static void test_normal_path_before_bind(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[8];

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_not_null(kbd);
    assert_not_null(mouse);

    /* No lease: the bytes go to the NORMAL queue. */
    feed1(0x1E);
    assert_eq(1, input_route_test_normal_kbd_bytes());

    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
    assert_eq(0, input_route_test_normal_kbd_bytes());

    /* And the NORMAL queue drives the poll. */
    feed1(0x9E);
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLIN) != 0);
}

/* ── The lease: the owner reads, everybody else is shut out ──── */

static void test_lease_owner_reads_others_busy(void)
{
    file_t *kbd, *mouse, *other;
    uint8_t buf[8];
    uint64_t generation = 0;
    uint32_t modifiers = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    other = route_open(INPUT_DEVICE_KEYBOARD);

    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, &modifiers));
    assert_true(generation != 0);

    feed1(0x1E);

    /* The owner reads the ACTIVE queue. */
    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
    /* The NORMAL queue stays empty: the bytes did not leak. */
    assert_eq(0, input_route_test_normal_kbd_bytes());

    /* Every other file on the device is shut out. */
    assert_eq(-EBUSY, input_route_read(other, 0, sizeof(buf), buf));
    assert_true((input_route_poll(other, POLLIN, NULL) & POLLERR) != 0);
    /* The owner is ready, not failed. */
    feed1(0x9E);
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLIN) != 0);
    assert_false((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
}

/* ── An empty ACTIVE queue is EAGAIN ─────────────────────────── */

static void test_empty_active_queue_is_eagain(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[8];

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    assert_eq(-EAGAIN, input_route_read(kbd, 0, sizeof(buf), buf));
}

/* ── Only the FINAL close revokes ───────────────────────────── */

static void test_dup_revokes_only_on_final_close(void)
{
    file_t *kbd, *mouse, *other;
    uint8_t buf[8];
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    other = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));

    /* A second reference to the same open file description. */
    file_get(kbd);
    assert_eq(2, kbd->refcount);

    /* Dropping one reference is not the final close: the lease lives. */
    route_close(kbd);
    assert_eq(-EBUSY, input_route_read(other, 0, sizeof(buf), buf));

    /* The final close revokes the lease. */
    route_close(kbd);
    assert_eq(0, input_route_read(other, 0, sizeof(buf), buf));
}

/* ── Closing ANY bound file revokes the whole lease ─────────── */

static void test_close_any_bound_file_revokes_lease(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[8];

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    feed1(0x1E);
    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));

    /* The mouse file is part of the same lease: closing it tears the
     * whole lease down, so the keyboard file falls back to NORMAL. */
    route_close(mouse);
    assert_eq(0, input_route_read(kbd, 0, sizeof(buf), buf));
    feed1(0x1E);
    assert_eq(0, input_route_test_normal_kbd_bytes());
    feed1(0x9E);
    feed1(0x1E);
    assert_eq(1, input_route_test_normal_kbd_bytes());
}

/* ── A recycled file address must not release a new lease ────── */

static void test_recycled_address_does_not_release_new_lease(void)
{
    file_t *first, *second, *mouse;
    uint64_t gen1 = 0, gen2 = 0, gen3 = 0;

    route_reset();
    first = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), first, mouse, &gen1, NULL));

    /* The final close of the first file revokes the lease. */
    route_close(first);

    /* The pool hands the very same address out again. */
    second = route_open(INPUT_DEVICE_KEYBOARD);
    assert_true(second == first);

    /* A new lease on the recycled address. */
    assert_eq(0, input_route_bind(view(), second, mouse, &gen2, NULL));
    assert_true(gen2 > gen1);

    /* Revoke it through the generation, then close the recycled file:
     * the stale record must not release anything twice. */
    input_route_unbind(view(), gen2, 0);
    route_close(second);
    assert_eq(0, input_route_test_alloc_double_free());
    assert_eq(0, input_route_test_file_double_free());

    /* The next lease is still handed out cleanly. */
    second = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), second, mouse, &gen3, NULL));
    assert_true(gen3 > gen2);
}

/* ── Overflow: a sequence that does not fit, the 65th event ──── */

static void test_keyboard_active_queue_overflow(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[8];
    int i;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    /* Fill the queue to (almost) its usable capacity of 255 bytes. */
    for (i = 0; i < 127; i++) { feed1(0x1E); feed1(0x9E); }

    /* A two-byte sequence does not fit any more: it is rejected as a
     * whole, never truncated. */
    feed1(0xE0);
    feed1(0x1D);

    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
    /* The mouse queue is a different queue: the keyboard overflow does
     * not make the mouse file look failed. */
    assert_false((input_route_poll(mouse, POLLIN, NULL) & POLLERR) != 0);
}

static void test_mouse_active_queue_overflow(void)
{
    file_t *kbd, *mouse;
    mouse_event_t events[80];
    mouse_event_t ev;
    int i;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    memset(&ev, 0, sizeof(ev));
    ev.dx = 1;
    for (i = 0; i < 65; i++) input_route_mouse_event(&ev);

    assert_eq(-EOVERFLOW, input_route_read(mouse, 0, sizeof(events), events));
    assert_true((input_route_poll(mouse, POLLIN, NULL) & POLLERR) != 0);
}

/* ── A sequence is never published in halves ─────────────────── */

static void test_boundary_sequences_never_publish_half(void)
{
    static const uint8_t e0[]        = { 0xE0, 0x1D };
    static const uint8_t printscr[]   = { 0xE0, 0x2A, 0xE0, 0x37 };
    static const uint8_t pause[]      = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };
    static const struct {
        const uint8_t *seq;
        size_t len;
    } cases[] = {
        { e0, sizeof(e0) },
        { printscr, sizeof(printscr) },
        { pause, sizeof(pause) },
    };
    /* Every revoke reason, including the explicit cleanup (0). */
    static const int reasons[] = { 0, EACCES, ESTALE, EIO };
    size_t c;

    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        size_t split;
        size_t r;

        /* The whole sequence at once is published whole. */
        route_reset();
        {
            file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
            file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
            uint8_t buf[16];
            assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
            feed(cases[c].seq, cases[c].len);
            assert_eq(cases[c].len, drain_bytes(kbd, buf, sizeof(buf)));
        }

        /* At every fragment point and with EVERY revoke reason: no half
         * sequence, on the ACTIVE path and on the NORMAL path. */
        for (r = 0; r < sizeof(reasons) / sizeof(reasons[0]); r++) {
            for (split = 1; split < cases[c].len; split++) {
                file_t *kbd, *mouse;
                uint8_t buf[16];
                int64_t got;
                size_t  normal;

                route_reset();
                kbd = route_open(INPUT_DEVICE_KEYBOARD);
                mouse = route_open(INPUT_DEVICE_MOUSE);
                assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

                feed(cases[c].seq, split);
                /* Nothing is published yet: the ACTIVE queue is empty, so
                 * the read says EAGAIN ("no bytes") — not "0 bytes", which
                 * a collapsed errno cannot express. */
                assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));

                /* Revoke in the middle of the sequence. */
                input_route_unbind(view(), 0, reasons[r]);

                if (reasons[r] == 0) {
                    /* An explicit cleanup: the endpoint falls back to the
                     * NORMAL path and can be leased again. */
                    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
                } else {
                    /* A revoked endpoint is dead: it reports the reason
                     * and it cannot be leased again. */
                    assert_eq(-reasons[r],
                              input_route_read(kbd, 0, sizeof(buf), buf));
                    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
                    assert_true(input_route_bind(view(), kbd, mouse, NULL, NULL) < 0);
                }

                feed(cases[c].seq + split, cases[c].len - split);

                /* The ACTIVE path: the fragment crossed the epoch boundary,
                 * so it was ISOLATED — it is never published, whole or
                 * half.  A live endpoint says so out of band (-EOVERFLOW /
                 * DESYNC); a dead one keeps reporting its revoke reason.
                 * The two are DIFFERENT answers, so the assertion has to
                 * tell them apart instead of accepting any zero. */
                got = drain_bytes(kbd, buf, sizeof(buf));
                if (reasons[r] == 0) {
                    assert_eq(-EOVERFLOW, got);
                } else {
                    assert_eq(-reasons[r], got);
                }
                /* The NORMAL path is held to the same rule: an isolated
                 * fragment never reaches it either. */
                normal = input_route_test_normal_kbd_bytes();
                assert_eq(0, normal);
            }
        }
    }
}

/* ── A make that crosses an epoch is isolated until its break ── */

static void test_cross_epoch_make_is_isolated_until_break(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[16];
    uint64_t generation = 0;
    uint32_t modifiers = 0;
    int64_t got;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    /* The sequence starts in the pre-lease epoch. */
    feed1(0xE0);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, &modifiers));

    /* The make completes in the new epoch: it is isolated, so the
     * consumer never sees a half-truth — and the ACTIVE stream says so
     * out of band (-EOVERFLOW / DESYNC). */
    feed1(0x1D);
    assert_eq(-EOVERFLOW, drain_bytes(kbd, buf, sizeof(buf)));

    /* The physical state still advanced: the key IS held. */
    input_route_unbind(view(), generation, 0);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, &modifiers));
    assert_true((modifiers & INPUT_ROUTE_MOD_CTRL) != 0);
    /* The new lease is consistent again: the queue is empty, so the read
     * says EAGAIN. */
    assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));

    /* The physical snapshot remains internal; the UAPI exposes Caps
     * alone.  The new consumer saw no Ctrl press, so isolate its break. */
    feed1(0xE0);
    feed1(0x9D);
    got = drain_bytes(kbd, buf, sizeof(buf));
    assert_eq(-EAGAIN, got);

    /* The next make is published normally. */
    feed1(0xE0);
    feed1(0x1D);
    assert_eq(2, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0xE0, buf[0]);
    assert_eq(0x1D, buf[1]);
}

/* ── The cross-epoch make puts the ACTIVE path into DESYNC ──── */

static void test_cross_epoch_make_reports_desync(void)
{
    file_t *kbd, *mouse, *other;
    uint8_t buf[16];
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    other = route_open(INPUT_DEVICE_KEYBOARD);

    /* The sequence starts in the pre-lease epoch, completes in the
     * lease's epoch. */
    feed1(0xE0);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));
    feed1(0x1D);

    /* The frame was swallowed, but the consumer is TOLD that its key
     * state may have diverged: the poll reports POLLERR ... */
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
    /* ... and it stays reported: polling does not consume the flag. */
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
    /* ... and the read tells the consumer which error it is.  The spec
     * §4.2 state table names EOVERFLOW for the DESYNC state. */
    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));

    /* STICKY: the prohibition continues until the app cleans up or the
     * lease is finally closed.  The read is NOT consumed by the first
     * read: the second one fails the same way. */
    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);

    /* A file that is not the lease owner is shut out with EBUSY: it
     * never sees the owner's error, and the owner's error never
     * downgrades the owner's own lease to "busy". */
    assert_eq(-EBUSY, input_route_read(other, 0, sizeof(buf), buf));
    assert_true((input_route_poll(other, POLLIN, NULL) & POLLERR) != 0);
}

/* ── A new lease starts from a known-consistent state ────────── */

static void test_rebind_restores_keyboard_reads(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[16];
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    feed1(0xE0);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));
    feed1(0x1D);
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);

    /* The sticky prohibition lasts for the WHOLE lease: the read keeps
     * reporting the error, no matter how often it is retried. */
    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));
    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));

    input_route_unbind(view(), generation, 0);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
    assert_false((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
    assert_eq(-EAGAIN, input_route_read(kbd, 0, sizeof(buf), buf));

    feed1(0x1E);
    assert_eq(POLLIN, input_route_poll(kbd, POLLIN, NULL) & (POLLIN | POLLERR));
    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
}

/* ── Binding while a key is held produces no new DOWN ───────── */

static void test_bind_with_held_key_produces_no_new_down(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[16];
    uint32_t modifiers = 0;
    int64_t got;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    /* Shift goes down before the lease: it belongs to the NORMAL path. */
    feed1(0x2A);
    assert_eq(1, input_route_test_normal_kbd_bytes());

    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, &modifiers));
    /* The snapshot tells the new consumer what is already held. */
    assert_true((modifiers & INPUT_ROUTE_MOD_SHIFT) != 0);

    /* The consumer saw no press: the held key release stays isolated. */
    feed1(0xAA);
    got = drain_bytes(kbd, buf, sizeof(buf));
    assert_eq(-EAGAIN, got);
}

/* ── The Caps typematic must not flip the latch ─────────────── */

static void test_caps_typematic_does_not_flip(void)
{
    file_t *kbd, *mouse;
    uint32_t modifiers = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    feed1(0x3A);                 /* the Caps make: ON */
    feed1(0x3A);                 /* the auto-repeat: no flip */
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, &modifiers));
    assert_true((modifiers & INPUT_ROUTE_MOD_CAPS) != 0);

    input_route_unbind(view(), 0, 0);
    feed1(0xBA);                 /* the Caps release: the latch stays */
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, &modifiers));
    assert_true((modifiers & INPUT_ROUTE_MOD_CAPS) != 0);

    input_route_unbind(view(), 0, 0);
    feed1(0x3A);                 /* the next make: OFF */
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, &modifiers));
    assert_false((modifiers & INPUT_ROUTE_MOD_CAPS) != 0);
}

/* ── The mouse button isolation keeps the movement ───────────── */

static void test_mouse_button_isolation_keeps_movement(void)
{
    file_t *kbd, *mouse;
    mouse_event_t ev, events[4];

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    /* The button goes down before the lease. */
    memset(&ev, 0, sizeof(ev));
    ev.buttons = 0x01;
    ev.dx = 0;
    input_route_mouse_event(&ev);

    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    /* The movement after the lease is delivered; the button the
     * consumer never saw pressed is masked out of the state. */
    memset(&ev, 0, sizeof(ev));
    ev.buttons = 0x01;
    ev.dx = 7;
    input_route_mouse_event(&ev);

    assert_eq(1, drain_events(mouse, events, 4));
    assert_eq(7, events[0].dx);
    assert_eq(0, events[0].buttons);

    /* The release of the isolated button is swallowed as well. */
    memset(&ev, 0, sizeof(ev));
    ev.buttons = 0x00;
    ev.dx = 3;
    input_route_mouse_event(&ev);
    assert_eq(1, drain_events(mouse, events, 4));
    assert_eq(0, events[0].buttons);
}

/* ── The lock order: route → NORMAL queue ────────────────────── */

static void test_lock_order_is_route_then_normal_queue(void)
{
    const void *route_lock;

    route_reset();
    feed1(0x1E);

    /* The route lock is the first lock the route takes. */
    route_lock = input_route_test_trace_first_lock();
    assert_not_null(route_lock);

    /* The NORMAL queue's own lock is taken INSIDE the route lock. */
    assert_eq(2, input_route_test_trace_first_depth(input_route_test_device_lock()));
    /* The recorded trace is balanced. */
    assert_eq(0, input_route_test_trace_mismatch());
    assert_eq(0, input_route_test_trace_depth_now());
}

/* ── No lost wakeup at the check → register boundary ─────────── */

static void test_no_lost_wakeup_at_register_boundary(void)
{
    file_t *kbd, *mouse;
    poll_table_t pt;
    const void *route_lock;
    uint32_t mask;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    assert_eq(0, poll_table_setup(&pt, 4));

    /* The publish lands between the readiness check and the waiter
     * registration — the classic lost-wakeup window. */
    input_route_test_set_poll_wait_hook(feed_hook_publish);
    mask = input_route_poll(kbd, POLLIN, &pt);
    input_route_test_set_poll_wait_hook(NULL);

    /* The publish was not lost: the poll reports the data. */
    assert_true((mask & POLLIN) != 0);
    /* And the registered waiter was woken. */
    assert_true(input_route_test_wake_count() > 0);

    /* The mock lock is not a no-op: the re-entrant acquisition the
     * injection forces is visible in the recorded trace. */
    route_lock = input_route_test_trace_first_lock();
    assert_not_null(route_lock);
    assert_true(input_route_test_trace_reentry_depth(route_lock) > 0);
    assert_eq(0, input_route_test_trace_mismatch());

    poll_table_destroy(&pt);
}

/* ── The unbind generation rules ─────────────────────────────── */

static void test_unbind_generation_rules(void)
{
    file_t *kbd, *mouse, *other;
    uint8_t buf[8];
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    other = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));
    assert_true(generation != 0);

    /* A wrong generation must not release the lease. */
    input_route_unbind(view(), generation + 1, 0);
    assert_eq(-EBUSY, input_route_read(other, 0, sizeof(buf), buf));

    /* Another view must not release the lease either. */
    input_route_unbind(&view_token + 1, generation, 0);
    assert_eq(-EBUSY, input_route_read(other, 0, sizeof(buf), buf));

    /* The exact generation releases it. */
    input_route_unbind(view(), generation, 0);
    assert_eq(0, input_route_read(other, 0, sizeof(buf), buf));

    /* A repeated cleanup is a no-op. */
    input_route_unbind(view(), generation, 0);
    assert_eq(0, input_route_read(other, 0, sizeof(buf), buf));
}

/* ── A revoked lease reports the reason ──────────────────────── */

static void test_revoked_lease_reports_the_reason(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[8];
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));

    input_route_unbind(view(), generation, EACCES);

    assert_eq(-EACCES, input_route_read(kbd, 0, sizeof(buf), buf));
    assert_true((input_route_poll(kbd, POLLIN, NULL) & POLLERR) != 0);
}

/* ── The revoke resets the transient modifier state ───────────── */

/*
 * The shell must not inherit the modifier keys the GUI session held:
 * the route resets its transient modifier state when the lease is
 * revoked, while the PHYSICAL state (the keys are still held) is not.
 *
 * The NORMAL sink is the observer: after the lease is gone the next
 * frame is published there with the route's logical modifier snapshot,
 * and that snapshot must not carry the modifier the GUI session held.
 */
static void test_revoke_resets_the_transient_modifier_state(void)
{
    file_t *kbd, *mouse;
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);

    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));

    /* Ctrl goes down inside the lease: the transient modifier state
     * follows the events, so the route now holds Ctrl. */
    feed1(0x1D);
    assert_eq(0, input_route_test_normal_kbd_bytes());

    /* The lease is released. */
    input_route_unbind(view(), generation, 0);

    /* The next frame goes to the NORMAL path — the shell's — and the
     * modifier snapshot it carries must NOT contain the modifier the
     * GUI session held. */
    feed1(0x1E);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    assert_eq(0, input_route_test_normal_kbd_modifiers());
}

/* ── The overflow warning is rate-limited, never silenced ─────── */

/*
 * Under a sustained overflow the warning fired on EVERY rejected
 * sequence and flooded the serial console — the one channel the
 * recovery canary reads.  The FIRST occurrence of each distinct
 * condition must still be logged (the user has to learn that the
 * input stream was lost); the repeats are suppressed.
 */
static void test_overflow_warning_is_rate_limited_but_not_silent(void)
{
    file_t *kbd, *mouse;
    uint64_t generation = 0;
    uint8_t buf[8];
    mouse_event_t events[80];
    mouse_event_t ev;
    int i;
    int saved_level = g_log_level;

    /* The warning is gated on the log level: raise it so the mock's
     * counter sees the message. */
    g_log_level = LOG_WARN;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));

    /* Fill the ACTIVE keyboard queue, then keep pushing sequences that
     * do not fit: every one of them is rejected. */
    for (i = 0; i < 127; i++) { feed1(0x1E); feed1(0x9E); }
    for (i = 0; i < 20; i++) {
        feed1(0xE0);
        feed1((i & 1) ? 0x9D : 0x1D);
    }

    /* The first keyboard overflow was logged ... */
    assert_eq(1, input_route_test_warn_kbd_overflow());
    /* ... and the repeats were not: the console is not flooded. */
    assert_eq(1, input_route_test_warn_total());

    /* The mouse queue is a DIFFERENT condition: its first overflow is
     * logged as well, so no distinct condition is silenced. */
    memset(&ev, 0, sizeof(ev));
    ev.dx = 1;
    for (i = 0; i < 65; i++) input_route_mouse_event(&ev);
    for (i = 0; i < 20; i++) input_route_mouse_event(&ev);
    assert_eq(1, input_route_test_warn_mouse_overflow());
    assert_eq(2, input_route_test_warn_total());

    /* The stream really was lost: the reader is told so. */
    assert_eq(-EOVERFLOW, input_route_read(kbd, 0, sizeof(buf), buf));
    assert_eq(-EOVERFLOW, input_route_read(mouse, 0, sizeof(events), events));

    g_log_level = saved_level;
}

/* ── The release unlinks the file UNDER the route lock ───────── */

/*
 * A concurrent reader that observes a NULL dev_private gets -EINVAL
 * ("bad argument") instead of the revoke reason, so the route file must
 * be unlinked ATOMICALLY with the revoke: the clear happens while the
 * route lock is still held.
 *
 * The observer runs when a lock is released, so the fixture can look at
 * the file at the exact moment the route lock is given up: the file must
 * already be unlinked there.
 */
static file_t       *release_watched;
static const void   *release_route_lock;
static int          release_saw_route_lock;
static int          release_saw_unlinked;

static void release_lock_observer(const void *lock)
{
    if (lock != release_route_lock)
        return;
    release_saw_route_lock = 1;
    if (release_watched && release_watched->dev_private == NULL)
        release_saw_unlinked = 1;
}

static void test_release_unlinks_the_file_under_the_route_lock(void)
{
    file_t *kbd, *mouse;
    uint64_t generation = 0;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_true(kbd != NULL);
    assert_true(mouse != NULL);
    assert_eq(0, input_route_bind(view(), kbd, mouse, &generation, NULL));
    assert_true(kbd->dev_private != NULL);

    /* Learn the route lock: it is the first lock the route takes. */
    input_route_test_trace_reset();
    {
        uint8_t probe[4];
        (void)input_route_read(kbd, 0, sizeof(probe), probe);
    }
    release_route_lock = input_route_test_trace_first_lock();
    assert_not_null(release_route_lock);

    release_watched = kbd;
    release_saw_route_lock = 0;
    release_saw_unlinked = 0;
    input_route_test_set_lock_release_hook(release_lock_observer);
    input_route_release_file(kbd);
    input_route_test_set_lock_release_hook(NULL);
    release_watched = NULL;

    /* The route lock was given up during the release ... */
    assert_true(release_saw_route_lock);
    /* ... and the file was already unlinked at that moment. */
    assert_true(release_saw_unlinked);
}

/* ── The ACTIVE queues survive a drain-then-refill ──────────── */

static void test_active_queue_survives_drain_and_refill(void)
{
    file_t *kbd, *mouse;
    uint8_t buf[300];
    mouse_event_t events[80];
    mouse_event_t ev;
    int i;

    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    mouse = route_open(INPUT_DEVICE_MOUSE);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    /* Fill, drain half of it, refill: the unread bytes must survive. */
    for (i = 0; i < 50; i++) {
        uint8_t sc = 0x11 + (uint8_t)(i & 0x0F);
        feed1(sc);
        feed1((uint8_t)(sc | 0x80u));
    }
    assert_eq(50, drain_bytes(kbd, buf, 50));
    for (i = 0; i < 25; i++) {
        uint8_t sc = 0x21 + (uint8_t)(i & 0x0F);
        feed1(sc);
        feed1((uint8_t)(sc | 0x80u));
    }

    assert_eq(100, drain_bytes(kbd, buf, sizeof(buf)));
    /* The 50 bytes that were NOT drained come first, in order. */
    for (i = 0; i < 25; i++) {
        uint8_t sc = 0x11 + (uint8_t)((25 + i) & 0x0F);
        assert_eq(sc, buf[2 * i]);
        assert_eq((uint8_t)(sc | 0x80u), buf[2 * i + 1]);
    }
    for (i = 0; i < 25; i++) {
        uint8_t sc = 0x21 + (uint8_t)(i & 0x0F);
        assert_eq(sc, buf[50 + 2 * i]);
        assert_eq((uint8_t)(sc | 0x80u), buf[50 + 2 * i + 1]);
    }

    /* The same for the mouse queue. */
    memset(&ev, 0, sizeof(ev));
    for (i = 0; i < 40; i++) {
        ev.dx = (int16_t)(i + 1);
        input_route_mouse_event(&ev);
    }
    assert_eq(20, drain_events(mouse, events, 20));
    for (i = 0; i < 20; i++) {
        ev.dx = (int16_t)(100 + i);
        input_route_mouse_event(&ev);
    }
    assert_eq(40, drain_events(mouse, events, 80));
    /* The 20 events that were NOT drained come first, in order. */
    for (i = 0; i < 20; i++)
        assert_eq(21 + i, events[i].dx);
    for (i = 0; i < 20; i++)
        assert_eq(100 + i, events[20 + i].dx);
}

/* Lease teardown must quarantine all held input, including typematic. */
static void test_revoke_isolates_held_input(void)
{
    for (int how = 0; how < 3; how++) {
        route_reset();
        file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
        file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
        file_t *reader = route_open(INPUT_DEVICE_KEYBOARD);
        assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
        feed1(0x1e);
        mouse_event_t ev = {.buttons = 1};
        input_route_mouse_event(&ev);
        if (how == 0) input_route_unbind(view(), 0, 0);
        else if (how == 1) route_close(kbd);
        else input_route_unbind(view(), 0, EACCES);
        feed1(0x1e);
        feed1(0x9e);
        uint8_t bytes[8];
        assert_eq(0, input_route_read(reader, 0, sizeof(bytes), bytes));
        ev.dx = 7;
        input_route_mouse_event(&ev);
        mouse_event_t out;
        assert_eq(sizeof(out), input_route_test_normal_read_mouse(&out, sizeof(out)));
        assert_eq(0, out.buttons);
        assert_eq(7, out.dx);
        ev.buttons = 0;
        input_route_mouse_event(&ev);
        ev.buttons = 1;
        input_route_mouse_event(&ev);
        mouse_event_t events[2];
        assert_eq(sizeof(events), input_route_test_normal_read_mouse(events, sizeof(events)));
        assert_eq(1, events[1].buttons);
        feed1(0x1e);
        assert_eq(1, input_route_read(reader, 0, sizeof(bytes), bytes));
    }
}

static void test_cross_epoch_modifier_never_reaches_normal_snapshot(void)
{
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    feed1(0xe0);
    input_route_unbind(view(), 0, 0);
    feed1(0x1d);
    feed1(0x2e);
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    feed1(0xe0); feed1(0x1d); /* isolated typematic */
    feed1(0x2e);
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    feed1(0xe0); feed1(0x9d);
    feed1(0xe0); feed1(0x1d);
    feed1(0x2e);
    assert_eq(INPUT_ROUTE_MOD_CTRL, input_route_test_normal_kbd_modifiers());
}

static void test_left_right_modifiers_are_independent(void)
{
    const uint8_t left[] = {0x2a, 0x1d, 0x38};
    const uint8_t right[] = {0x36, 0x1d, 0x38};
    const uint32_t want[] = {1, 2, 4};
    for (int i = 0; i < 3; i++) {
        for (int reverse = 0; reverse < 2; reverse++) {
            route_reset();
            feed1(left[i]);
            if (i) feed1(0xe0);
            feed1(right[i]);
            if (reverse && i) feed1(0xe0);
            feed1((reverse ? right[i] : left[i]) | 0x80);
            feed1(0x1e);
            assert_eq(want[i], input_route_test_normal_kbd_modifiers());
            if (!reverse && i) feed1(0xe0);
            feed1((reverse ? left[i] : right[i]) | 0x80);
            feed1(0x1e);
            assert_eq(0, input_route_test_normal_kbd_modifiers());
        }
    }
}

static void test_bind_discards_only_leased_normal_backlog(void)
{
    for (int with_mouse = 0; with_mouse < 2; with_mouse++) {
        route_reset();
        file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
        file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
        feed1(0x1e); feed1(0x9e);
        mouse_event_t ev = {.dx = 4};
        input_route_mouse_event(&ev);
        input_route_test_trace_reset();
        assert_eq(0, input_route_bind(view(), kbd, with_mouse ? mouse : NULL, NULL, NULL));
        input_route_unbind(view(), 0, 0);
        uint8_t bytes[8];
        assert_eq(0, input_route_read(kbd, 0, sizeof(bytes), bytes));
        mouse_event_t out;
        assert_eq(with_mouse ? 0 : sizeof(out), input_route_read(mouse, 0, sizeof(out), &out));
        assert_eq(2, input_route_test_trace_first_depth(input_route_test_device_lock()));
        assert_eq(0, input_route_test_trace_mismatch());
        assert_eq(0, input_route_test_trace_depth_now());
    }
}

static void test_bind_wakes_normal_pollers(void)
{
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
    file_t *other = route_open(INPUT_DEVICE_KEYBOARD);
    poll_table_t kpt, mpt;
    assert_eq(0, poll_table_setup(&kpt, 1));
    assert_eq(0, poll_table_setup(&mpt, 1));
    assert_eq(0, input_route_poll(other, POLLIN, &kpt));
    assert_eq(0, input_route_poll(mouse, POLLIN, &mpt));
    assert_eq(1, kpt.nent);
    assert_eq(1, mpt.nent);
    input_route_test_wake_reset();
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
    assert_eq(2, input_route_test_wake_count());
    assert_eq(POLLERR, input_route_poll(other, POLLIN, NULL));
    poll_table_destroy(&kpt);
    poll_table_destroy(&mpt);
}

/* A quarantined right modifier must not keep a newly pressed left
 * modifier logically held after the left modifier is released. */
static void test_isolated_modifier_cannot_resurrect_its_other_side(void)
{
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    feed1(0xe0); feed1(0x1d);
    input_route_unbind(view(), 0, 0);
    feed1(0x1d); feed1(0x9d); feed1(0x2e);
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    feed1(0xe0); feed1(0x1d); feed1(0x2e);
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    feed1(0xe0); feed1(0x9d);
    feed1(0xe0); feed1(0x1d); feed1(0x2e);
    assert_eq(INPUT_ROUTE_MOD_CTRL, input_route_test_normal_kbd_modifiers());
}

static void test_partial_sequence_across_bind_and_revoke_stays_isolated(void)
{
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    /* A sequence begun by NORMAL cannot become a GUI-owned press. */
    feed1(0xe0);
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    feed1(0x1d);
    input_route_unbind(view(), 0, 0);
    feed1(0xe0); feed1(0x1d); feed1(0x2e);
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    /* Release clears quarantine; a fresh press can take effect. */
    feed1(0xe0); feed1(0x9d);
    feed1(0xe0); feed1(0x1d); feed1(0x2e);
    assert_eq(INPUT_ROUTE_MOD_CTRL, input_route_test_normal_kbd_modifiers());
}

static void test_keyboard_only_replacement_preserves_mouse_quarantine(void)
{
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
    file_t *next_kbd = route_open(INPUT_DEVICE_KEYBOARD);
    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));
    mouse_event_t ev = {.buttons = 1};
    input_route_mouse_event(&ev);
    assert_eq(0, input_route_bind(view(), next_kbd, NULL, NULL, NULL));
    ev.dx = 5;
    input_route_mouse_event(&ev);
    mouse_event_t out;
    assert_eq(sizeof(out), input_route_test_normal_read_mouse(&out, sizeof(out)));
    assert_eq(0, out.buttons);
    assert_eq(5, out.dx);
    input_route_unbind(view(), 0, 0);
    ev.dx = 6;
    input_route_mouse_event(&ev);
    assert_eq(sizeof(out), input_route_test_normal_read_mouse(&out, sizeof(out)));
    assert_eq(0, out.buttons);
}

static void test_bind_isolates_held_modifiers_until_fresh_press(void)
{
    const uint8_t codes[] = {0x2a, 0x36, 0x1d, 0x1d, 0x38, 0x38};
    const uint8_t extended[] = {0, 0, 0, 1, 0, 1};
    const uint32_t mods[] = {1, 1, 2, 2, 4, 4};
    for (int i = 0; i < 6; i++) {
        route_reset();
        file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
        if (extended[i]) feed1(0xe0);
        feed1(codes[i]);
        uint32_t initial;
        assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, &initial));
        assert_eq(mods[i], initial);
        if (extended[i]) feed1(0xe0);
        feed1(codes[i]); /* held key typematic must not become new DOWN */
        uint8_t buf[8];
        assert_eq(-EAGAIN, input_route_read(kbd, 0, sizeof(buf), buf));
        if (extended[i]) feed1(0xe0);
        feed1(codes[i] | 0x80);
        assert_eq(-EAGAIN, input_route_read(kbd, 0, sizeof(buf), buf));
        if (extended[i]) feed1(0xe0);
        feed1(codes[i]);
        assert_eq(extended[i] ? 2 : 1, input_route_read(kbd, 0, sizeof(buf), buf));
        assert_eq(codes[i], buf[extended[i] ? 1 : 0]);
    }
}

static input_ps2_frame_t make_usb_frame(uint16_t key, uint8_t is_make)
{
    input_ps2_frame_t f;
    memset(&f, 0, sizeof(f));
    f.physical_key = key;
    f.is_make = is_make;
    if (key & INPUT_PS2_KEY_E0) {
        f.bytes[0] = 0xE0;
        f.bytes[1] = (uint8_t)((key & 0x7Fu) | (is_make ? 0x00u : 0x80u));
        f.length = 2;
    } else {
        f.bytes[0] = (uint8_t)((key & 0x7Fu) | (is_make ? 0x00u : 0x80u));
        f.length = 1;
    }
    return f;
}

static input_ps2_frame_t make_usb_printscreen_frame(uint8_t is_make)
{
    input_ps2_frame_t f;
    memset(&f, 0, sizeof(f));
    f.is_make = is_make;
    f.is_special = 1;
    f.length = 4;
    if (is_make) {
        f.bytes[0] = 0xE0; f.bytes[1] = 0x2A;
        f.bytes[2] = 0xE0; f.bytes[3] = 0x37;
    } else {
        f.bytes[0] = 0xE0; f.bytes[1] = 0xB7;
        f.bytes[2] = 0xE0; f.bytes[3] = 0xAA;
    }
    return f;
}

static void test_usb_batch_ps2_partial(void)
{
    uint8_t buf[16];
    input_ps2_frame_t usb_a = make_usb_frame(0x1E, 1);

    /* PS/2 starts E0, USB submits complete 1E, PS/2 finishes 1D. */
    route_reset();
    feed1(0xE0);
    input_route_keyboard_usb_frames(&usb_a, 1);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    feed1(0x1D);
    assert_eq(3, input_route_test_normal_kbd_bytes());
    assert_eq(3, input_route_test_normal_read_kbd(buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
    assert_eq(0xE0, buf[1]);
    assert_eq(0x1D, buf[2]);
    assert_eq(INPUT_ROUTE_MOD_CTRL, input_route_test_normal_kbd_modifiers());

    /* Lease switch: PS/2 partial sequence across bind triggers DESYNC,
     * and USB batch does not clear PS/2's existing DESYNC. */
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    feed1(0xE0);
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    input_route_keyboard_usb_frames(&usb_a, 1);
    assert_eq(POLLIN, input_route_poll(kbd, POLLIN, NULL) & (POLLIN | POLLERR));
    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
    feed1(0x1D);
    assert_eq(POLLERR, input_route_poll(kbd, POLLIN, NULL) & (POLLIN | POLLERR));
    assert_eq(-EOVERFLOW, drain_bytes(kbd, buf, sizeof(buf)));
    input_ps2_frame_t usb_a_rel = make_usb_frame(0x1E, 0);
    input_route_keyboard_usb_frames(&usb_a_rel, 1);
    assert_eq(POLLERR, input_route_poll(kbd, POLLIN, NULL) & (POLLIN | POLLERR));
    assert_eq(-EOVERFLOW, drain_bytes(kbd, buf, sizeof(buf)));
}

static void test_dual_owners(void)
{
    uint8_t buf[16];
    mouse_event_t mev;

    /* 1. PS/2 Ctrl + USB Ctrl: 1 make, first release silent, last release 1 break. */
    route_reset();
    input_ps2_frame_t usb_ctrl_make = make_usb_frame(0x1D, 1);
    input_ps2_frame_t usb_ctrl_break = make_usb_frame(0x1D, 0);
    feed1(0x1D);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    input_route_keyboard_usb_frames(&usb_ctrl_make, 1);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    feed1(0x9D);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    assert_eq(INPUT_ROUTE_MOD_CTRL, input_route_test_normal_kbd_modifiers());
    input_route_keyboard_usb_frames(&usb_ctrl_break, 1);
    assert_eq(2, input_route_test_normal_kbd_bytes());
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    assert_eq(2, input_route_test_normal_read_kbd(buf, sizeof(buf)));
    assert_eq(0x1D, buf[0]);
    assert_eq(0x9D, buf[1]);

    /* 2. Hardware PS/2 typematic duplicate make is suppressed at the raw
     *    scancode layer; NORMAL repeat is driven by software timer instead. */
    feed1(0x1E);
    feed1(0x1E);
    assert_eq(1, input_route_test_normal_kbd_bytes());
    assert_eq(1, input_route_test_normal_read_kbd(buf, sizeof(buf)));
    assert_eq(1, input_route_test_timer_is_armed());
    feed1(0x9E);
    assert_eq(1, input_route_test_normal_read_kbd(buf, sizeof(buf)));
    assert_eq(0, input_route_test_timer_is_armed());

    /* 3. Caps Lock flips only on aggregate 0 -> 1. */
    input_ps2_frame_t usb_caps_make = make_usb_frame(0x3A, 1);
    input_ps2_frame_t usb_caps_break = make_usb_frame(0x3A, 0);
    feed1(0x3A);
    assert_eq(INPUT_ROUTE_MOD_CAPS, input_route_test_normal_kbd_modifiers());
    input_route_keyboard_usb_frames(&usb_caps_make, 1);
    assert_eq(INPUT_ROUTE_MOD_CAPS, input_route_test_normal_kbd_modifiers());
    feed1(0xBA); /* PS/2 release while USB holds Caps */
    assert_eq(INPUT_ROUTE_MOD_CAPS, input_route_test_normal_kbd_modifiers());
    feed1(0x3A); /* PS/2 re-press while USB holds Caps: 1->1, no flip */
    assert_eq(INPUT_ROUTE_MOD_CAPS, input_route_test_normal_kbd_modifiers());
    feed1(0xBA);
    input_route_keyboard_usb_frames(&usb_caps_break, 1); /* 1->0 */
    input_route_keyboard_usb_frames(&usb_caps_make, 1);  /* 0->1 flips off */
    assert_eq(0, input_route_test_normal_kbd_modifiers());
    input_route_keyboard_usb_frames(&usb_caps_break, 1);

    /* 4. Held key, PrintScreen, and mouse button at bind cannot be bypassed by other source. */
    route_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    file_t *mouse = route_open(INPUT_DEVICE_MOUSE);
    feed1(0x1E);
    static const uint8_t ps_make[] = {0xE0, 0x2A, 0xE0, 0x37};
    static const uint8_t ps_break[] = {0xE0, 0xB7, 0xE0, 0xAA};
    feed(ps_make, sizeof(ps_make));
    mouse_event_t ps2_btn1 = {.buttons = 1};
    input_route_mouse_event(&ps2_btn1);

    assert_eq(0, input_route_bind(view(), kbd, mouse, NULL, NULL));

    input_ps2_frame_t usb_a_make = make_usb_frame(0x1E, 1);
    input_ps2_frame_t usb_a_break = make_usb_frame(0x1E, 0);
    input_ps2_frame_t usb_ps_make = make_usb_printscreen_frame(1);
    input_ps2_frame_t usb_ps_break = make_usb_printscreen_frame(0);
    input_route_keyboard_usb_frames(&usb_a_make, 1);
    input_route_keyboard_usb_frames(&usb_ps_make, 1);
    assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));

    mouse_event_t usb_btn1_move = {.dx = 5, .buttons = 1};
    input_route_mouse_usb_event(&usb_btn1_move);
    assert_eq(1, drain_events(mouse, &mev, 1));
    assert_eq(5, mev.dx);
    assert_eq(0, mev.buttons);

    /* PS/2 releases while USB still holds: stays isolated. */
    feed1(0x9E);
    feed(ps_break, sizeof(ps_break));
    mouse_event_t ps2_btn0 = {.buttons = 0};
    input_route_mouse_event(&ps2_btn0);
    assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(1, drain_events(mouse, &mev, 1));
    assert_eq(0, mev.buttons);

    /* USB releases: aggregate 1->0 clears isolation. */
    input_route_keyboard_usb_frames(&usb_a_break, 1);
    input_route_keyboard_usb_frames(&usb_ps_break, 1);
    mouse_event_t usb_btn0 = {.buttons = 0};
    input_route_mouse_usb_event(&usb_btn0);
    assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(1, drain_events(mouse, &mev, 1));
    assert_eq(0, mev.buttons);

    /* Fresh press from USB now succeeds. */
    input_route_keyboard_usb_frames(&usb_a_make, 1);
    input_route_keyboard_usb_frames(&usb_ps_make, 1);
    assert_eq(5, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x1E, buf[0]);
    assert_eq(0xE0, buf[1]);
    input_route_mouse_usb_event(&usb_btn1_move);
    assert_eq(1, drain_events(mouse, &mev, 1));
    assert_eq(1, mev.buttons);

    /* 5. USB release batch preserves PS/2 Ctrl/buttons, emits break for USB-only Shift/buttons. */
    route_reset();
    feed1(0x1D);
    input_route_mouse_event(&ps2_btn1);
    input_route_test_normal_reset();

    input_ps2_frame_t usb_shift_make = make_usb_frame(0x2A, 1);
    input_ps2_frame_t usb_shift_break = make_usb_frame(0x2A, 0);
    input_ps2_frame_t usb_hold[2] = {usb_ctrl_make, usb_shift_make};
    input_route_keyboard_usb_frames(usb_hold, 2);
    mouse_event_t usb_btn12 = {.buttons = 3};
    input_route_mouse_usb_event(&usb_btn12);
    input_route_test_normal_reset();

    input_ps2_frame_t usb_rel[2] = {usb_ctrl_break, usb_shift_break};
    input_route_keyboard_usb_frames(usb_rel, 2);
    assert_eq(1, input_route_test_normal_read_kbd(buf, sizeof(buf)));
    assert_eq(0xAA, buf[0]);
    input_route_mouse_usb_event(&usb_btn0);
    assert_eq(sizeof(mev), input_route_test_normal_read_mouse(&mev, sizeof(mev)));
    assert_eq(1, mev.buttons);

    /* 6. Cross-epoch PS/2 break while USB holds same key: keep isolation + DESYNC;
     * subsequent PS/2 press/repeat does not leak. */
    route_reset();
    kbd = route_open(INPUT_DEVICE_KEYBOARD);
    input_ps2_frame_t usb_rctrl_make = make_usb_frame(INPUT_PS2_KEY_E0 | 0x1D, 1);
    input_route_keyboard_usb_frames(&usb_rctrl_make, 1);
    feed1(0xE0); feed1(0x1D);
    feed1(0xE0); /* begin E0 9D break in epoch 1 */
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    feed1(0x9D); /* cross-epoch PS/2 break while USB still holds 0x11D */
    assert_eq(POLLERR, input_route_poll(kbd, POLLIN, NULL) & (POLLIN | POLLERR));
    assert_eq(-EOVERFLOW, drain_bytes(kbd, buf, sizeof(buf)));
    /* Unbind back to NORMAL; USB still holds 0x11D so isolation remains. */
    input_route_unbind(view(), 0, 0);
    input_route_test_normal_reset();
    feed1(0xE0); feed1(0x1D); /* PS/2 re-press */
    feed1(0xE0); feed1(0x1D); /* PS/2 repeat */
    assert_eq(0, input_route_test_normal_kbd_bytes());

    /* 7. Mouse PS/2 wheel does not re-emit on USB movement. */
    route_reset();
    mouse_event_t ps2_wheel = {.dx = 0, .dy = 0, .wheel = 1, .buttons = 0};
    input_route_mouse_event(&ps2_wheel);
    assert_eq(sizeof(mev), input_route_test_normal_read_mouse(&mev, sizeof(mev)));
    assert_eq(1, mev.wheel);
    mouse_event_t usb_move = {.dx = 4, .dy = -3, .wheel = 0, .buttons = 0};
    input_route_mouse_usb_event(&usb_move);
    assert_eq(sizeof(mev), input_route_test_normal_read_mouse(&mev, sizeof(mev)));
    assert_eq(4, mev.dx);
    assert_eq(-3, mev.dy);
    assert_eq(0, mev.wheel);
}

HOST_CASE(input_route, test_usb_batch_ps2_partial, NULL, test_usb_batch_ps2_partial, NULL);
static void test_normal_software_key_repeat(void)
{
    uint8_t buf[16];

    /* 1. PS/2 Backspace: 40-tick delay, 4-tick interval, zero synthetic raw bytes. */
    route_reset();
    input_route_test_timer_reset();
    feed1(0x0E); /* Backspace make */
    assert_eq(1, input_route_test_normal_kbd_bytes());
    assert_eq(1, input_route_test_timer_is_armed());
    assert_eq(0u, input_route_test_normal_repeat_count());

    input_route_test_timer_advance_ticks(39);
    assert_eq(0u, input_route_test_normal_repeat_count());

    input_route_test_timer_advance_ticks(1); /* +40 ticks */
    assert_eq(1u, input_route_test_normal_repeat_count());
    assert_eq(0x0Eu, input_route_test_normal_repeat_last_key());
    assert_eq(1, input_route_test_normal_kbd_bytes()); /* raw ring untouched */

    input_route_test_timer_advance_ticks(12); /* +3 intervals */
    assert_eq(4u, input_route_test_normal_repeat_count());
    assert_eq(1, input_route_test_normal_kbd_bytes());

    /* Release stops repeat and disarms timer. */
    feed1(0x8E);
    assert_eq(0, input_route_test_timer_is_armed());
    input_route_test_timer_advance_ticks(20);
    assert_eq(4u, input_route_test_normal_repeat_count());

    /* 2. USB HID Arrow Left (E0 0x4B): identical unified repeat timing. */
    route_reset();
    input_route_test_timer_reset();
    input_ps2_frame_t usb_left_make = make_usb_frame(INPUT_PS2_KEY_E0 | 0x4B, 1);
    input_ps2_frame_t usb_left_break = make_usb_frame(INPUT_PS2_KEY_E0 | 0x4B, 0);
    input_route_keyboard_usb_frames(&usb_left_make, 1);
    assert_eq(1, input_route_test_timer_is_armed());
    input_route_test_timer_advance_ticks(40);
    assert_eq(1u, input_route_test_normal_repeat_count());
    assert_eq((uint16_t)(INPUT_PS2_KEY_E0 | 0x4B), input_route_test_normal_repeat_last_key());
    input_route_test_timer_advance_ticks(4);
    assert_eq(2u, input_route_test_normal_repeat_count());
    input_route_keyboard_usb_frames(&usb_left_break, 1);
    assert_eq(0, input_route_test_timer_is_armed());

    /* 3. Modifier immunity + live Shift modifier snapshot during repeat. */
    route_reset();
    input_route_test_timer_reset();
    feed1(0x2A); /* Left Shift make -> must NOT arm repeat */
    assert_eq(0, input_route_test_timer_is_armed());
    feed1(0xAA); /* Left Shift break */
    feed1(0x1E); /* 'a' make -> arms repeat */
    assert_eq(1, input_route_test_timer_is_armed());
    feed1(0x2A); /* press Shift while holding 'a' -> keeps 'a' repeating with SHIFT */
    input_route_test_timer_advance_ticks(40);
    assert_eq(1u, input_route_test_normal_repeat_count());
    assert_eq(0x1Eu, input_route_test_normal_repeat_last_key());
    assert_eq(INPUT_ROUTE_MOD_SHIFT, input_route_test_normal_repeat_last_mods());
    feed1(0xAA); /* release Shift -> next repeat drops SHIFT */
    input_route_test_timer_advance_ticks(4);
    assert_eq(2u, input_route_test_normal_repeat_count());
    assert_eq(0u, input_route_test_normal_repeat_last_mods());
    feed1(0x9E);
    assert_eq(0, input_route_test_timer_is_armed());

    /* 4. Last-key-wins + dual-source hold release semantics. */
    route_reset();
    input_route_test_timer_reset();
    feed1(0x1E); /* 'a' on PS/2 */
    input_route_test_timer_advance_ticks(20);
    feed1(0x30); /* 'b' on PS/2 -> switches repeat to 'b' with fresh 40-tick delay */
    input_route_test_timer_advance_ticks(20); /* total 40 from 'a', 20 from 'b' */
    assert_eq(0u, input_route_test_normal_repeat_count());
    feed1(0x9E); /* release 'a' -> 'b' keeps repeating */
    input_route_test_timer_advance_ticks(20); /* 40 from 'b' */
    assert_eq(1u, input_route_test_normal_repeat_count());
    assert_eq(0x30u, input_route_test_normal_repeat_last_key());
    /* Also hold 'b' on USB; releasing PS/2 'b' keeps repeat active until USB releases. */
    input_ps2_frame_t usb_b_make = make_usb_frame(0x30, 1);
    input_ps2_frame_t usb_b_break = make_usb_frame(0x30, 0);
    input_route_keyboard_usb_frames(&usb_b_make, 1);
    feed1(0xB0); /* PS/2 'b' break while USB still holds 'b' */
    assert_eq(1, input_route_test_timer_is_armed());
    input_route_test_timer_advance_ticks(4);
    assert_eq(2u, input_route_test_normal_repeat_count());
    input_route_keyboard_usb_frames(&usb_b_break, 1); /* aggregate 1->0 */
    assert_eq(0, input_route_test_timer_is_armed());

    /* 5. input_route_bind() stops NORMAL repeat immediately and ACTIVE lease never repeats. */
    route_reset();
    input_route_test_timer_reset();
    file_t *kbd = route_open(INPUT_DEVICE_KEYBOARD);
    feed1(0x1E);
    assert_eq(1, input_route_test_timer_is_armed());
    assert_eq(0, input_route_bind(view(), kbd, NULL, NULL, NULL));
    assert_eq(0, input_route_test_timer_is_armed());
    input_route_test_timer_advance_ticks(60);
    assert_eq(0u, input_route_test_normal_repeat_count());
    /* Fresh key pressed during ACTIVE lease does not arm kernel repeat. */
    feed1(0x30);
    assert_eq(0, input_route_test_timer_is_armed());
    assert_eq(1, drain_bytes(kbd, buf, sizeof(buf)));
    assert_eq(0x30, buf[0]);
    /* Duplicate PS/2 typematic make during ACTIVE lease is suppressed. */
    feed1(0x30);
    assert_eq(-EAGAIN, drain_bytes(kbd, buf, sizeof(buf)));
    input_route_unbind(view(), 0, 0);
}

HOST_CASE(input_route, test_dual_owners, NULL, test_dual_owners, NULL);
HOST_CASE(input_route, test_normal_software_key_repeat, NULL, test_normal_software_key_repeat, NULL);
HOST_CASE(input_route, test_bind_isolates_held_modifiers_until_fresh_press, NULL, test_bind_isolates_held_modifiers_until_fresh_press, NULL);
HOST_CASE(input_route, test_isolated_modifier_cannot_resurrect_its_other_side, NULL, test_isolated_modifier_cannot_resurrect_its_other_side, NULL);
HOST_CASE(input_route, test_partial_sequence_across_bind_and_revoke_stays_isolated, NULL, test_partial_sequence_across_bind_and_revoke_stays_isolated, NULL);
HOST_CASE(input_route, test_keyboard_only_replacement_preserves_mouse_quarantine, NULL, test_keyboard_only_replacement_preserves_mouse_quarantine, NULL);
HOST_CASE(input_route, test_bind_wakes_normal_pollers, NULL, test_bind_wakes_normal_pollers, NULL);
HOST_CASE(input_route, test_revoke_isolates_held_input, NULL, test_revoke_isolates_held_input, NULL);
HOST_CASE(input_route, test_cross_epoch_modifier_never_reaches_normal_snapshot, NULL, test_cross_epoch_modifier_never_reaches_normal_snapshot, NULL);
HOST_CASE(input_route, test_left_right_modifiers_are_independent, NULL, test_left_right_modifiers_are_independent, NULL);
HOST_CASE(input_route, test_bind_discards_only_leased_normal_backlog, NULL, test_bind_discards_only_leased_normal_backlog, NULL);
HOST_CASE(input_route, test_normal_path_before_bind, NULL, test_normal_path_before_bind, NULL);
HOST_CASE(input_route, test_lease_owner_reads_others_busy, NULL, test_lease_owner_reads_others_busy, NULL);
HOST_CASE(input_route, test_empty_active_queue_is_eagain, NULL, test_empty_active_queue_is_eagain, NULL);
HOST_CASE(input_route, test_dup_revokes_only_on_final_close, NULL, test_dup_revokes_only_on_final_close, NULL);
HOST_CASE(input_route, test_close_any_bound_file_revokes_lease, NULL, test_close_any_bound_file_revokes_lease, NULL);
HOST_CASE(input_route, test_recycled_address_does_not_release_new_lease, NULL, test_recycled_address_does_not_release_new_lease, NULL);
HOST_CASE(input_route, test_keyboard_active_queue_overflow, NULL, test_keyboard_active_queue_overflow, NULL);
HOST_CASE(input_route, test_mouse_active_queue_overflow, NULL, test_mouse_active_queue_overflow, NULL);
HOST_CASE(input_route, test_active_queue_survives_drain_and_refill, NULL, test_active_queue_survives_drain_and_refill, NULL);
HOST_CASE(input_route, test_boundary_sequences_never_publish_half, NULL, test_boundary_sequences_never_publish_half, NULL);
HOST_CASE(input_route, test_cross_epoch_make_is_isolated_until_break, NULL, test_cross_epoch_make_is_isolated_until_break, NULL);
HOST_CASE(input_route, test_cross_epoch_make_reports_desync, NULL, test_cross_epoch_make_reports_desync, NULL);
HOST_CASE(input_route, test_rebind_restores_keyboard_reads, NULL, test_rebind_restores_keyboard_reads, NULL);
HOST_CASE(input_route, test_bind_with_held_key_produces_no_new_down, NULL, test_bind_with_held_key_produces_no_new_down, NULL);
HOST_CASE(input_route, test_caps_typematic_does_not_flip, NULL, test_caps_typematic_does_not_flip, NULL);
HOST_CASE(input_route, test_mouse_button_isolation_keeps_movement, NULL, test_mouse_button_isolation_keeps_movement, NULL);
HOST_CASE(input_route, test_revoke_resets_the_transient_modifier_state, NULL, test_revoke_resets_the_transient_modifier_state, NULL);
HOST_CASE(input_route, test_release_unlinks_the_file_under_the_route_lock, NULL, test_release_unlinks_the_file_under_the_route_lock, NULL);
HOST_CASE(input_route, test_overflow_warning_is_rate_limited_but_not_silent, NULL, test_overflow_warning_is_rate_limited_but_not_silent, NULL);
HOST_CASE(input_route, test_lock_order_is_route_then_normal_queue, NULL, test_lock_order_is_route_then_normal_queue, NULL);
HOST_CASE(input_route, test_no_lost_wakeup_at_register_boundary, NULL, test_no_lost_wakeup_at_register_boundary, NULL);
HOST_CASE(input_route, test_unbind_generation_rules, NULL, test_unbind_generation_rules, NULL);
HOST_CASE(input_route, test_revoked_lease_reports_the_reason, NULL, test_revoked_lease_reports_the_reason, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
