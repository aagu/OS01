/* @os01-test
 * id: test_gui_input_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: gui-input-suite
 * framework: none
 * scenarios: [gui.gui.input_decode, gui.gui.input_nonce, gui.gui.input_platform, gui.gui.input_lvgl]
 */
/* Aggregated GUI input host suite (decode + nonce + platform + lvgl). */
#define HOSTTEST_SUITE_ID gui_input_suite
#include "test_framework.h"

/* ══ Section 1: gui_input_decode ══ */
/*
 * test_gui_input_decode.c — native input API + pure userspace PS/2 decoder
 *
 * GUI-2 plan Task 5.  The decoder (libgui/src/input_ps2.c) is PURE — no
 * device access, no locks, no LVGL — so this hosttest needs no device
 * mock: it host-compiles the REAL production decoder and drives it byte
 * by byte, exactly like the kernel-side framer test of Task 2.
 *
 * Contract under test (design spec §5.1 / §6.1):
 *   - US ASCII layout: letters use Shift XOR Caps, digits/punctuation
 *     use Shift only;
 *   - left and right Shift/Ctrl/Alt are tracked separately and keep
 *     distinct physical identities (0x11D = right Ctrl, ...);
 *   - an UP event carries the identity of its DOWN and codepoint == 0;
 *   - a repeated make (typematic) produces NO event and does not flip
 *     Caps again;
 *   - PrintScreen (E0 2A E0 37 / E0 B7 E0 AA) and Pause
 *     (E1 1D 45 E1 9D C5) are swallowed WITHOUT an event and WITHOUT
 *     polluting the Shift/Ctrl state — the ghost-Shift failure the
 *     whole plan exists to prevent;
 *   - a truncated prefix survives 99 ms and is dropped at 100 ms;
 *   - an unknown scan code reports the physical identity but no
 *     character;
 *   - KP slash / KP Enter are supported as their own physical keys;
 *   - PageUp / PageDown / Insert and the numpad NumLock layout report
 *     the physical key identity ONLY — they never masquerade as text
 *     or as arrow keys.
 */
#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <gui/gui_input.h>
#include <gui/gui_input_ps2.h>

/* ── Decoder fixture ─────────────────────────────────────────── */

typedef struct {
    gui_ps2_state_t state;
    gui_key_event_t event;
    int             events;   /* events produced so far */
} decoder_t;

static void dec_init(decoder_t *d, uint16_t modifiers)
{
    gui_ps2_init(&d->state, modifiers);
    memset(&d->event, 0, sizeof(d->event));
    d->events = 0;
}

/* Feed one byte.  Returns 1 when the decoder produced an event. */
static int dec_feed(decoder_t *d, uint8_t byte, uint64_t now_ms)
{
    int rc = gui_ps2_feed(&d->state, byte, now_ms, &d->event);

    assert_true(rc == 0 || rc == 1);
    if (rc == 1) {
        d->events++;
        return 1;
    }
    return 0;
}

/* Feed a whole sequence and count the events it produced. */
static int dec_feed_seq(decoder_t *d, const uint8_t *bytes, size_t len,
                        uint64_t now_ms)
{
    int produced = 0;

    for (size_t i = 0; i < len; i++) {
        if (dec_feed(d, bytes[i], now_ms + (uint64_t)i))
            produced++;
    }
    return produced;
}

/* Table rows carry a name so a failure points at the exact case; the
 * framework's assert_eq only reports file:line. */
static void assert_case_eq(const char *name, long expected, long actual)
{
    if (expected != actual)
        printf("  [case] %s: expected %ld, got %ld\n", name, expected, actual);
    assert_eq(expected, actual);
}

/* ── 1. The frozen public API surface ────────────────────────── */

/* The native action values and the modifier bit layout are FROZEN: the
 * LVGL adapter (Task 7) and the application code depend on them. */
static void test_public_action_values_are_frozen(void) {
    assert_eq(0, (int)GUI_KEY_DOWN);
    assert_eq(1, (int)GUI_KEY_UP);
    assert_eq(2, (int)GUI_KEY_REPEAT);
}

/* The modifier bits are frozen in this exact order. */
static void test_public_modifier_bits_are_frozen(void) {
    assert_eq(1 << 0, (int)GUI_MOD_LSHIFT);
    assert_eq(1 << 1, (int)GUI_MOD_RSHIFT);
    assert_eq(1 << 2, (int)GUI_MOD_LCTRL);
    assert_eq(1 << 3, (int)GUI_MOD_RCTRL);
    assert_eq(1 << 4, (int)GUI_MOD_LALT);
    assert_eq(1 << 5, (int)GUI_MOD_RALT);
    assert_eq(1 << 6, (int)GUI_MOD_CAPS);
}

/* The native event types are plain fixed-width fields: no LVGL key
 * constant or LVGL type ever appears in them. */
static void test_public_types_stay_native(void) {
    gui_key_event_t key;
    gui_pointer_event_t ptr;

    memset(&key, 0, sizeof(key));
    memset(&ptr, 0, sizeof(ptr));

    assert_eq(0, (int)key.action);
    assert_eq(0, (long)key.physical_key);
    assert_eq(0, (long)key.modifiers);
    assert_eq(0, (long)key.codepoint);

    assert_eq(0, (long)ptr.x);
    assert_eq(0, (long)ptr.y);
    assert_eq(0, (int)ptr.buttons);
    assert_eq(0, (int)ptr.changed_buttons);
    assert_eq(0, (int)ptr.wheel);
}

/* ── 2. US ASCII translation ─────────────────────────────────── */

typedef struct {
    const char *name;
    uint8_t     mods[2];      /* modifier make codes held while pressing */
    uint8_t     mod_count;
    uint8_t     code;         /* the key's Set 1 make code */
    uint32_t    codepoint;    /* the expected character */
    uint16_t    expect_mods;  /* the expected modifier snapshot */
} char_case_t;

static const char_case_t g_char_cases[] = {
    /* plain letters */
    { "a",              { 0x00, 0x00 }, 0, 0x1E, 97,  0 },
    { "z",              { 0x00, 0x00 }, 0, 0x2C, 122, 0 },
    /* shift alone */
    { "Shift+a",        { 0x2A, 0x00 }, 1, 0x1E, 65,  GUI_MOD_LSHIFT },
    { "RShift+a",       { 0x36, 0x00 }, 1, 0x1E, 65,  GUI_MOD_RSHIFT },
    { "Shift+z",        { 0x2A, 0x00 }, 1, 0x2C, 90,  GUI_MOD_LSHIFT },
    /* caps alone */
    { "Caps+a",         { 0x3A, 0x00 }, 1, 0x1E, 65,  GUI_MOD_CAPS },
    { "Caps+z",         { 0x3A, 0x00 }, 1, 0x2C, 90,  GUI_MOD_CAPS },
    /* caps XOR shift -> back to lower case */
    { "Caps+Shift+a",   { 0x3A, 0x2A }, 2, 0x1E, 97,  GUI_MOD_CAPS | GUI_MOD_LSHIFT },
    { "Caps+RShift+a",  { 0x3A, 0x36 }, 2, 0x1E, 97,  GUI_MOD_CAPS | GUI_MOD_RSHIFT },
    /* digits and punctuation: shift only, caps never applies */
    { "1",              { 0x00, 0x00 }, 0, 0x02, 49, 0 },
    { "Shift+1",        { 0x2A, 0x00 }, 1, 0x02, 33,  GUI_MOD_LSHIFT },
    { "0",              { 0x00, 0x00 }, 0, 0x0B, 48, 0 },
    { "Shift+0",        { 0x2A, 0x00 }, 1, 0x0B, 41,  GUI_MOD_LSHIFT },
    { "minus",         { 0x00, 0x00 }, 0, 0x0C, 45, 0 },
    { "Shift+minus",   { 0x2A, 0x00 }, 1, 0x0C, 95,  GUI_MOD_LSHIFT },
    { "semicolon",     { 0x00, 0x00 }, 0, 0x27, 59, 0 },
    { "Shift+semicolon", { 0x2A, 0x00 }, 1, 0x27, 58, GUI_MOD_LSHIFT },
    { "comma",         { 0x00, 0x00 }, 0, 0x33, 44, 0 },
    { "Shift+comma",   { 0x2A, 0x00 }, 1, 0x33, 60,  GUI_MOD_LSHIFT },
    { "slash",         { 0x00, 0x00 }, 0, 0x35, 47, 0 },
    { "Shift+slash",   { 0x2A, 0x00 }, 1, 0x35, 63,  GUI_MOD_LSHIFT },
    { "backquote",     { 0x00, 0x00 }, 0, 0x29, 96, 0 },
    { "Shift+backquote", { 0x2A, 0x00 }, 1, 0x29, 126, GUI_MOD_LSHIFT },
    /* space is not affected by shift */
    { "space",         { 0x00, 0x00 }, 0, 0x39, 32, 0 },
    { "Shift+space",   { 0x2A, 0x00 }, 1, 0x39, 32,  GUI_MOD_LSHIFT },
};

#define CHAR_CASE_COUNT ((int)(sizeof(g_char_cases) / sizeof(g_char_cases[0])))

/* The table above IS the US ASCII layout contract: letters use
 * Shift XOR Caps, everything else uses Shift only. */
static void test_ascii_translation_table(void) {
    for (int i = 0; i < CHAR_CASE_COUNT; i++) {
        const char_case_t *c = &g_char_cases[i];
        decoder_t d;
        uint64_t now = 1000;

        dec_init(&d, 0);

        for (int m = 0; m < c->mod_count; m++)
            assert_true(dec_feed(&d, c->mods[m], now++) == 1);

        assert_true(dec_feed(&d, c->code, now++) == 1);
        assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
        assert_case_eq(c->name, (long)c->codepoint, (long)d.event.codepoint);
        assert_case_eq(c->name, (long)c->expect_mods, (long)d.event.modifiers);
        assert_case_eq(c->name, (long)c->code, (long)d.event.physical_key);
    }
}

/* ── 3. Modifier identity ────────────────────────────────────── */

typedef struct {
    const char *name;
    uint8_t     bytes[2];
    uint8_t     length;
    uint16_t    physical_key;
    uint16_t    modifier;
} modifier_case_t;

static const modifier_case_t g_modifier_cases[] = {
    { "left shift",  { 0x2A, 0x00 }, 1, 0x02A, GUI_MOD_LSHIFT },
    { "right shift", { 0x36, 0x00 }, 1, 0x036, GUI_MOD_RSHIFT },
    { "left ctrl",   { 0x1D, 0x00 }, 1, 0x01D, GUI_MOD_LCTRL },
    { "right ctrl",  { 0xE0, 0x1D }, 2, 0x11D, GUI_MOD_RCTRL },
    { "left alt",    { 0x38, 0x00 }, 1, 0x038, GUI_MOD_LALT },
    { "right alt",   { 0xE0, 0x38 }, 2, 0x138, GUI_MOD_RALT },
};

#define MODIFIER_CASE_COUNT \
    ((int)(sizeof(g_modifier_cases) / sizeof(g_modifier_cases[0])))

/* Left and right Shift/Ctrl/Alt are separate physical keys with
 * separate modifier bits. */
static void test_modifier_keys_keep_distinct_identity(void) {
    for (int i = 0; i < MODIFIER_CASE_COUNT; i++) {
        const modifier_case_t *c = &g_modifier_cases[i];
        decoder_t d;

        dec_init(&d, 0);
        assert_true(dec_feed_seq(&d, c->bytes, c->length, 100) == 1);

        assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
        assert_case_eq(c->name, (long)c->physical_key, (long)d.event.physical_key);
        assert_case_eq(c->name, (long)c->modifier, (long)d.event.modifiers);
        assert_eq(0, d.event.codepoint);
    }
}

/* Holding both sides keeps BOTH bits — the sides never collapse. */
static void test_left_and_right_modifiers_are_independent(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed(&d, 0x1D, 10) == 1);   /* left ctrl */
    assert_eq(GUI_MOD_LCTRL, d.event.modifiers);

    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x1D }, 2, 11) == 1);
    assert_eq(0x11D, d.event.physical_key);
    assert_eq(GUI_MOD_LCTRL | GUI_MOD_RCTRL, d.event.modifiers);

    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x38 }, 2, 12) == 1);
    assert_eq(0x138, d.event.physical_key);
    assert_eq(GUI_MOD_LCTRL | GUI_MOD_RCTRL | GUI_MOD_RALT, d.event.modifiers);

    /* Releasing the right Ctrl clears only its own bit. */
    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x9D }, 2, 13) == 1);
    assert_eq((int)GUI_KEY_UP, (int)d.event.action);
    assert_eq(0x11D, d.event.physical_key);
    assert_eq(GUI_MOD_LCTRL | GUI_MOD_RALT, d.event.modifiers);
}

/* Ctrl / Alt combinations never produce a character. */
static void test_ctrl_and_alt_combinations_have_no_codepoint(void) {
    static const uint8_t ctrl[] = { 0x1D };
    static const uint8_t alt[]  = { 0x38 };

    for (int which = 0; which < 2; which++) {
        decoder_t d;

        dec_init(&d, 0);
        assert_true(dec_feed_seq(&d, which == 0 ? ctrl : alt, 1, 100) == 1);

        assert_true(dec_feed(&d, 0x1E, 101) == 1);   /* 'a' */
        assert_eq(0x01E, d.event.physical_key);
        assert_eq(0, d.event.codepoint);
    }
}

/* ── 4. Edges: UP, repeated make, Caps ───────────────────────── */

/* An UP event carries the identity of its DOWN and never a character. */
static void test_up_event_has_no_codepoint(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed(&d, 0x1E, 100) == 1);
    assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
    assert_eq(0x01E, d.event.physical_key);
    assert_eq(97, d.event.codepoint);

    assert_true(dec_feed(&d, 0x9E, 101) == 1);
    assert_eq((int)GUI_KEY_UP, (int)d.event.action);
    assert_eq(0x01E, d.event.physical_key);
    assert_eq(0, d.event.codepoint);
}

/* The UP of an E0 key keeps the E0 identity. */
static void test_up_event_keeps_e0_identity(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x1D }, 2, 100) == 1);
    assert_eq(0x11D, d.event.physical_key);

    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x9D }, 2, 101) == 1);
    assert_eq((int)GUI_KEY_UP, (int)d.event.action);
    assert_eq(0x11D, d.event.physical_key);
    assert_eq(0, d.event.codepoint);
}

/* A repeated make (typematic) is NOT a new edge: no event, and the
 * held state stays. */
static void test_repeated_make_produces_no_event(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed(&d, 0x1E, 100) == 1);
    assert_eq(1, d.events);

    assert_true(dec_feed(&d, 0x1E, 120) == 0);
    assert_true(dec_feed(&d, 0x1E, 140) == 0);
    assert_eq(1, d.events);

    /* The key is still held: its UP is still reported. */
    assert_true(dec_feed(&d, 0x9E, 160) == 1);
    assert_eq(2, d.events);
    assert_eq((int)GUI_KEY_UP, (int)d.event.action);
}

/* Caps flips only on a genuine up -> down edge. */
static void test_caps_flips_only_on_down_edge(void) {
    decoder_t d;

    dec_init(&d, 0);

    /* Caps down -> the latch turns on. */
    assert_true(dec_feed(&d, 0x3A, 100) == 1);
    assert_eq(0x03A, d.event.physical_key);
    assert_eq(GUI_MOD_CAPS, d.event.modifiers);

    /* The typematic repeat must NOT flip it again. */
    assert_true(dec_feed(&d, 0x3A, 120) == 0);
    assert_eq(GUI_MOD_CAPS, d.event.modifiers);

    /* 'a' is upper case now. */
    assert_true(dec_feed(&d, 0x1E, 130) == 1);
    assert_eq(65, d.event.codepoint);

    /* Caps up -> the latch stays on. */
    assert_true(dec_feed(&d, 0xBA, 140) == 1);
    assert_eq((int)GUI_KEY_UP, (int)d.event.action);
    assert_eq(GUI_MOD_CAPS, d.event.modifiers);

    /* Release 'a' so the next press is a real down edge. */
    assert_true(dec_feed(&d, 0x9E, 145) == 1);

    /* Caps down again -> the latch turns OFF (a real edge). */
    assert_true(dec_feed(&d, 0x3A, 150) == 1);
    assert_eq(0, d.event.modifiers);

    assert_true(dec_feed(&d, 0x1E, 160) == 1);
    assert_eq(97, d.event.codepoint);
}

/* ── 5. The special sequences must not pollute the modifiers ── */

/* PrintScreen make (E0 2A E0 37) and break (E0 B7 E0 AA) are swallowed:
 * no event at all and NO latched Shift. */
static void test_printscreen_does_not_pollute_modifiers(void) {
    static const uint8_t ps_make[]  = { 0xE0, 0x2A, 0xE0, 0x37 };
    static const uint8_t ps_break[] = { 0xE0, 0xB7, 0xE0, 0xAA };
    decoder_t d;

    dec_init(&d, 0);

    assert_eq(0, dec_feed_seq(&d, ps_make, 4, 100));
    assert_eq(0, d.events);
    assert_eq(0, d.event.modifiers);

    assert_eq(0, dec_feed_seq(&d, ps_break, 4, 200));
    assert_eq(0, d.events);
    assert_eq(0, d.event.modifiers);

    /* The ghost Shift is gone: 'a' is still lower case and no Shift
     * bit is reported. */
    assert_true(dec_feed(&d, 0x1E, 300) == 1);
    assert_eq(97, d.event.codepoint);
    assert_eq(0, d.event.modifiers);
}

/* Pause (E1 1D 45 E1 9D C5) is swallowed as a whole and must not latch
 * the fake Ctrl. */
static void test_pause_does_not_pollute_modifiers(void) {
    static const uint8_t pause[] = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };
    decoder_t d;

    dec_init(&d, 0);

    assert_eq(0, dec_feed_seq(&d, pause, 6, 100));
    assert_eq(0, d.events);
    assert_eq(0, d.event.modifiers);

    /* No Ctrl leaked: 'a' still produces a character. */
    assert_true(dec_feed(&d, 0x1E, 200) == 1);
    assert_eq(97, d.event.codepoint);
    assert_eq(0, d.event.modifiers);
}

/* The special sequences are also swallowed when they arrive in
 * fragments — a truncated prefix must never leak a fake modifier. */
static void test_special_sequences_are_swallowed_fragment_by_fragment(void) {
    static const uint8_t ps_make[] = { 0xE0, 0x2A, 0xE0, 0x37 };
    decoder_t d;

    dec_init(&d, 0);

    for (size_t i = 0; i < sizeof(ps_make); i++) {
        assert_true(dec_feed(&d, ps_make[i], 100 + (uint64_t)i) == 0);
        assert_eq(0, d.events);
        assert_eq(0, d.event.modifiers);
    }
}

/* ── 6. The E0 framing ───────────────────────────────────────── */

/* An E0 sequence produces its event only after the LAST byte, and
 * every fragment point keeps the state clean. */
static void test_e0_sequence_every_fragment_point(void) {
    static const uint8_t right_ctrl[] = { 0xE0, 0x1D };
    decoder_t d;

    for (size_t split = 1; split < sizeof(right_ctrl); split++) {
        dec_init(&d, 0);

        /* The prefix alone never produces an event. */
        for (size_t i = 0; i < split; i++)
            assert_true(dec_feed(&d, right_ctrl[i], 100 + (uint64_t)i) == 0);
        assert_eq(0, d.events);

        /* The tail completes the sequence. */
        for (size_t i = split; i < sizeof(right_ctrl); i++)
            assert_true(dec_feed(&d, right_ctrl[i], 100 + (uint64_t)i) == 1);

        assert_eq(1, d.events);
        assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
        assert_eq(0x11D, d.event.physical_key);
        assert_eq(GUI_MOD_RCTRL, d.event.modifiers);
    }
}

/* A truncated prefix survives 99 ms and is dropped at 100 ms. */
static void test_truncated_prefix_expires_after_100ms(void) {
    decoder_t d;

    /* 99 ms: the prefix is still pending, so the tail is decoded as
     * the right Ctrl. */
    dec_init(&d, 0);
    assert_true(dec_feed(&d, 0xE0, 0) == 0);
    gui_ps2_expire(&d.state, 99);
    assert_true(dec_feed(&d, 0x1D, 99) == 1);
    assert_eq(0x11D, d.event.physical_key);
    assert_eq(GUI_MOD_RCTRL, d.event.modifiers);

    /* 100 ms: the prefix is gone, so the tail is a bare left Ctrl. */
    dec_init(&d, 0);
    assert_true(dec_feed(&d, 0xE0, 0) == 0);
    gui_ps2_expire(&d.state, 100);
    assert_true(dec_feed(&d, 0x1D, 100) == 1);
    assert_eq(0x01D, d.event.physical_key);
    assert_eq(GUI_MOD_LCTRL, d.event.modifiers);
}

/* A prefix that timed out must not resurrect itself when the late
 * byte finally arrives. */
static void test_late_byte_after_expired_prefix_starts_a_fresh_sequence(void) {
    decoder_t d;

    dec_init(&d, 0);
    assert_true(dec_feed(&d, 0xE0, 0) == 0);
    gui_ps2_expire(&d.state, 500);
    assert_true(dec_feed(&d, 0x1D, 500) == 1);
    assert_eq(0x01D, d.event.physical_key);
}

/* ── 7. Keys without a character ─────────────────────────────── */

/* An unknown scan code reports its physical identity and no
 * character. */
static void test_unknown_code_has_no_character(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed(&d, 0x77, 100) == 1);
    assert_eq(0x077, d.event.physical_key);
    assert_eq(0, d.event.codepoint);
    assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
}

/* KP slash and KP Enter are supported as their own physical keys and
 * never collide with the main keyboard '/' and Enter. */
static void test_keypad_slash_and_enter_are_supported(void) {
    decoder_t d;

    dec_init(&d, 0);

    /* KP slash (E0 35) */
    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x35 }, 2, 100) == 1);
    assert_eq(0x135, d.event.physical_key);
    assert_eq(0, d.event.codepoint);

    /* KP Enter (E0 1C) */
    assert_true(dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x1C }, 2, 101) == 1);
    assert_eq(0x11C, d.event.physical_key);
    assert_eq(0, d.event.codepoint);

    /* The main keyboard '/' is a character and a different key. */
    assert_true(dec_feed(&d, 0x35, 102) == 1);
    assert_eq(0x035, d.event.physical_key);
    assert_eq(47, d.event.codepoint);

    /* The main keyboard Enter is a different key as well. */
    assert_true(dec_feed(&d, 0x1C, 103) == 1);
    assert_eq(0x01C, d.event.physical_key);
    assert_eq(0, d.event.codepoint);
}

typedef struct {
    const char *name;
    uint8_t     bytes[2];
    uint8_t     length;
    uint16_t    physical_key;
} identity_only_case_t;

/* PageUp / PageDown / Insert and the numpad NumLock layout report the
 * physical key identity ONLY: no text, and never an arrow key. */
static const identity_only_case_t g_identity_only_cases[] = {
    { "numpad 7",         { 0x47, 0x00 }, 1, 0x047 },
    { "numpad 4",         { 0x4B, 0x00 }, 1, 0x04B },
    { "numpad 1",         { 0x4F, 0x00 }, 1, 0x04F },
    { "numpad 0",         { 0x52, 0x00 }, 1, 0x052 },
    { "numpad PageUp",    { 0x49, 0x00 }, 1, 0x049 },
    { "numpad PageDown",  { 0x51, 0x00 }, 1, 0x051 },
    { "NumLock",          { 0x45, 0x00 }, 1, 0x045 },
    { "keypad asterisk",  { 0x37, 0x00 }, 1, 0x037 },
    { "keypad minus",     { 0x4A, 0x00 }, 1, 0x04A },
    { "keypad plus",      { 0x4E, 0x00 }, 1, 0x04E },
    { "PageUp",           { 0xE0, 0x49 }, 2, 0x149 },
    { "PageDown",         { 0xE0, 0x51 }, 2, 0x151 },
    { "Insert",           { 0xE0, 0x52 }, 2, 0x152 },
    { "Home",             { 0xE0, 0x47 }, 2, 0x147 },
    { "End",              { 0xE0, 0x4F }, 2, 0x14F },
    { "Delete",           { 0xE0, 0x53 }, 2, 0x153 },
    { "up arrow",         { 0xE0, 0x48 }, 2, 0x148 },
    { "down arrow",       { 0xE0, 0x50 }, 2, 0x150 },
    { "left arrow",       { 0xE0, 0x4B }, 2, 0x14B },
    { "right arrow",      { 0xE0, 0x4D }, 2, 0x14D },
    /* The E0-prefixed 0x37 is a different key than the bare 0x37. */
    { "E0 0x37",          { 0xE0, 0x37 }, 2, 0x137 },
};

#define IDENTITY_ONLY_COUNT \
    ((int)(sizeof(g_identity_only_cases) / sizeof(g_identity_only_cases[0])))

static void test_navigation_and_numpad_report_physical_only(void) {
    for (int i = 0; i < IDENTITY_ONLY_COUNT; i++) {
        const identity_only_case_t *c = &g_identity_only_cases[i];
        decoder_t d;

        dec_init(&d, 0);
        assert_true(dec_feed_seq(&d, c->bytes, c->length, 100) == 1);

        assert_eq((int)GUI_KEY_DOWN, (int)d.event.action);
        assert_case_eq(c->name, (long)c->physical_key, (long)d.event.physical_key);
        assert_case_eq(c->name, 0, (long)d.event.codepoint);
    }
}

/* The navigation keys must never be confused with a digit: the numpad
 * 7 is not the character '7'. */
static void test_numpad_digits_are_not_text(void) {
    decoder_t d;

    dec_init(&d, 0);

    assert_true(dec_feed(&d, 0x47, 100) == 1);   /* numpad 7 */
    assert_eq(0x047, d.event.physical_key);
    assert_eq(0, d.event.codepoint);

    assert_true(dec_feed(&d, 0x0B, 101) == 1);   /* the main keyboard '0' */
    assert_eq(0x00B, d.event.physical_key);
    assert_eq(48, d.event.codepoint);
}

/* ── 8. The decoder contract itself ──────────────────────────── */

/* The state caches the character of every DOWN — Task 7's repeat policy
 * reads that cache — and clears it again on the matching UP. */
static void test_down_caches_the_character(void) {
    decoder_t d;
    unsigned slot;

    dec_init(&d, 0);
    slot = gui_ps2_key_slot(0x01E);

    assert_true(dec_feed(&d, 0x1E, 100) == 1);   /* 'a' down */
    assert_eq(97, d.state.cached[slot]);

    /* A modifier key caches no character. */
    assert_true(dec_feed(&d, 0x2A, 101) == 1);   /* left shift down */
    assert_eq(0, d.state.cached[gui_ps2_key_slot(0x02A)]);

    /* The matching UP clears the cache again. */
    assert_true(dec_feed(&d, 0x9E, 102) == 1);   /* 'a' up */
    assert_eq(0, d.state.cached[slot]);
}

/* A corrupt sequence is swallowed back to a boundary, and the byte that
 * broke it is consumed with it: the real key press inside the broken
 * sequence is lost.  That is the same trade the kernel framer makes
 * (frame_drop consumes the offending byte) — re-interpreting it could
 * resurrect a fake modifier. */
static void test_corrupt_sequence_consumes_the_offending_byte(void) {
    decoder_t d;

    dec_init(&d, 0);

    /* E0 2A expects an E0: the 'a' byte breaks the sequence and is
     * consumed together with it. */
    assert_eq(0, dec_feed_seq(&d, (const uint8_t[]){ 0xE0, 0x2A, 0x1E }, 3, 100));
    assert_eq(0, d.events);

    /* The decoder is back at a sequence boundary: the next 'a' is
     * decoded normally. */
    assert_true(dec_feed(&d, 0x1E, 101) == 1);
    assert_eq(97, d.event.codepoint);
    assert_eq(0x01E, d.event.physical_key);
}

/* A NULL state or a NULL output buffer is an argument error. */
static void test_feed_rejects_null_arguments(void) {
    decoder_t d;
    gui_key_event_t event;

    dec_init(&d, 0);
    memset(&event, 0, sizeof(event));

    errno = 0;
    assert_eq(-1, gui_ps2_feed(NULL, 0x1E, 0, &event));
    assert_eq(EINVAL, errno);

    errno = 0;
    assert_eq(-1, gui_ps2_feed(&d.state, 0x1E, 0, NULL));
    assert_eq(EINVAL, errno);
}

/* The NULL-state contract is ASYMMETRIC, and the header documents it:
 * gui_ps2_init() and gui_ps2_expire() have no return channel, so a NULL
 * state is SILENTLY IGNORED; gui_ps2_feed() has one, so it reports the
 * error.  This pins both halves of the asymmetry. */
static void test_null_state_is_silently_ignored_where_there_is_no_errno(void) {
    gui_key_event_t event;

    memset(&event, 0, sizeof(event));

    /* No return channel: no crash, and no error is reported. */
    errno = 0;
    gui_ps2_init(NULL, GUI_MOD_CAPS);
    gui_ps2_expire(NULL, 1000);
    assert_eq(0, errno);

    /* The errno channel still works: the caller IS told there. */
    errno = 0;
    assert_eq(-1, gui_ps2_feed(NULL, 0x1E, 0, &event));
    assert_eq(EINVAL, errno);
}

/* The initial modifier snapshot is the state the decoder starts from. */
static void test_init_applies_initial_modifiers(void) {
    decoder_t d;

    dec_init(&d, GUI_MOD_CAPS);

    assert_true(dec_feed(&d, 0x1E, 100) == 1);
    assert_eq(65, d.event.codepoint);
    assert_eq(GUI_MOD_CAPS, d.event.modifiers);
}

/* The decoder keeps its state in the caller's frame: it is a plain
 * stack-allocatable object. */
static void test_decoder_state_is_stack_allocatable(void) {
    gui_ps2_state_t state;
    gui_key_event_t event;

    memset(&state, 0, sizeof(state));
    memset(&event, 0, sizeof(event));

    gui_ps2_init(&state, 0);
    assert_eq(1, gui_ps2_feed(&state, 0x1E, 0, &event));
    assert_eq(97, event.codepoint);
}

/* ══ Section 2: gui_input_nonce ══ */
/*
 * test_gui_input_nonce.c — the GUI-2 input probe's nonce rule
 *
 * GUI-2 plan Task 10 (fix round 1).  The probe's CLI is `--nonce <hex>`:
 * the nonce is interpolated into the control file's path
 * (/tmp/gui-input-<hex>.ctl) and the probe unlinks that path when it
 * exits.  A nonce that is not hex could therefore escape /tmp.
 *
 * This fixture host-compiles the REAL rule (the header the guest probe
 * uses) and pins:
 *   - a valid nonce is a non-empty hex string of at most
 *     GUI_INPUT_NONCE_MAX_CHARS characters;
 *   - everything else — an empty string, a path, a shell fragment, a
 *     whitespace, an over-long string — is rejected;
 *   - the control path is exactly /tmp/gui-input-<hex>.ctl and can only
 *     ever live in /tmp;
 *   - a rejected nonce never produces a path (the output stays empty);
 *   - a NULL or a zero-length output buffer is rejected, and nothing is
 *     written to it.
 */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* The REAL production rule, shared with the guest probe. */
#include <gui_input_nonce.h>

/* The nonces the probe must accept. */
static const char *const k_valid[] = {
    "0",
    "a",
    "f",
    "ab12",
    "ABCDEF",
    "0123456789abcdef",
    "a1b2c3d4e5f60718",
    "a1b2c3d4e5f60718a1b2c3d4e5f60718",   /* exactly the maximum */
};

/* The nonces the probe must reject. */
static const char *const k_invalid[] = {
    "",
    "zz",
    "not-hex",
    "../../etc/shadow",
    "a b",
    "x;rm -rf /",
    "a/b",
    "a.b",
    "0x1234",
    "dead beef",
    "a\nb",
    "a\tb",
    "-1",
    "+1",
    "a1b2c3d4e5f60718a1b2c3d4e5f607189",   /* one over the maximum */
};

static void test_valid_nonces_are_accepted(void)
{
    size_t i;

    for (i = 0; i < sizeof(k_valid) / sizeof(k_valid[0]); i++) {
        assert_true(gui_input_nonce_is_valid(k_valid[i]));
    }
}

static void test_invalid_nonces_are_rejected(void)
{
    size_t i;

    for (i = 0; i < sizeof(k_invalid) / sizeof(k_invalid[0]); i++) {
        assert_false(gui_input_nonce_is_valid(k_invalid[i]));
    }
}

static void test_null_nonce_is_rejected(void)
{
    assert_false(gui_input_nonce_is_valid(NULL));
}

static void test_the_maximum_length_is_inclusive(void)
{
    char max[GUI_INPUT_NONCE_MAX_CHARS + 2];

    memset(max, 'a', sizeof(max) - 1u);
    max[sizeof(max) - 1u] = '\0';
    max[GUI_INPUT_NONCE_MAX_CHARS] = '\0';
    assert_true(gui_input_nonce_is_valid(max));

    max[GUI_INPUT_NONCE_MAX_CHARS] = 'a';
    max[GUI_INPUT_NONCE_MAX_CHARS + 1u] = '\0';
    assert_false(gui_input_nonce_is_valid(max));
}

static void test_the_control_path_is_exactly_the_fixed_shape(void)
{
    char path[128];
    size_t slashes = 0;
    size_t i;

    assert_eq(0, gui_input_nonce_ctl_path(path, sizeof(path), "a1b2c3d4"));
    assert_str_eq("/tmp/gui-input-a1b2c3d4.ctl", path);

    /* The path can only ever live in /tmp: exactly two separators, both
     * in the leading "/tmp/" and in the ".ctl" suffix's absence. */
    for (i = 0; path[i] != '\0'; i++) {
        if (path[i] == '/') {
            slashes++;
            assert_true(i < 6u);      /* only the leading "/tmp/" */
        }
    }
    assert_eq(2, slashes);
    assert_true(strstr(path, "..") == NULL);
}

static void test_a_rejected_nonce_never_builds_a_path(void)
{
    char path[128];
    size_t i;

    for (i = 0; i < sizeof(k_invalid) / sizeof(k_invalid[0]); i++) {
        memset(path, 'X', sizeof(path));
        assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), k_invalid[i]));
        /* The output is emptied, so a caller that ignores the result
         * still cannot build a path outside /tmp. */
        assert_str_eq("", path);
    }
}

static void test_a_too_small_buffer_is_rejected(void)
{
    char path[8];

    memset(path, 'X', sizeof(path));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "a1b2c3d4"));
    assert_str_eq("", path);
}

static void test_a_null_output_buffer_is_rejected(void)
{
    /* The output buffer is mandatory.  Without the guard the builder
     * would dereference NULL before it could reject anything. */
    assert_eq(-1, gui_input_nonce_ctl_path(NULL, 128u, "a1b2c3d4"));
}

static void test_a_zero_length_output_buffer_is_rejected(void)
{
    char path[128];

    memset(path, 'X', sizeof(path));
    assert_eq(-1, gui_input_nonce_ctl_path(path, 0u, "a1b2c3d4"));
    /* Nothing was written: a zero-length buffer is rejected before the
     * builder touches the output. */
    assert_eq('X', path[0]);
    assert_eq('X', path[1]);
    assert_eq('X', path[sizeof(path) - 1u]);
}

static void test_a_path_escape_cannot_be_built(void)
{
    char path[128];

    /* The classic escapes are rejected by construction. */
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "../../etc/shadow"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "../x"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "/etc/shadow"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "a/../b"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "a b"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "a;rm -rf /"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "`id`"));
    assert_eq(-1, gui_input_nonce_ctl_path(path, sizeof(path), "$(id)"));
}

/* ══ Section 3: gui_input_platform ══ */
/*
 * test_gui_input_platform.c — 生命周期、FIFO、公平泵与平台错误收敛
 *
 * GUI-2 plan Task 6.  The fixture host-compiles the REAL libgui input
 * unit (libgui/src/input.c + libgui/src/input_lvgl.c + the REAL LVGL
 * adapter) and links it against the recording runtime in
 * hosttests/mock/gui_test_runtime.{c,h}.
 *
 * Contract under test (design spec §5.1 / §5.2):
 *
 *   Lifecycle
 *     - the creation order is fixed (alive → open → allocate → LVGL
 *       objects → acquire → bind → attach) and every stage rolls back in
 *       reverse order, keeping the FIRST errno;
 *     - the fd / lease / mapping net counts return to the baseline after
 *       a failed creation;
 *     - the keyboard is required; the mouse degrades to keyboard-only
 *       ONLY for ENOENT / ENODEV and only when require_mouse == false;
 *     - a second create on the same platform is EBUSY and leaves the
 *       first input intact;
 *     - a failed creation that did NOT acquire the view must not release
 *       the platform's pre-existing display ownership;
 *     - an offscreen synthetic input never touches a device;
 *     - only the Caps latch is seeded into the decoder: the aggregate
 *       Shift/Ctrl/Alt bits of the lease snapshot are never planted.
 *
 *   Pump and platform
 *     - a mouse read that is not a multiple of 8 bytes is EIO;
 *     - a short keyboard read is legal and the prefix is carried over;
 *     - EINTR / EAGAIN / the legacy empty read end the round without an
 *       error;
 *     - POLLERR takes the latched reason from one non-blocking read,
 *       POLLHUP is ESTALE and POLLNVAL is EBADF;
 *     - the 512-item FIFO stops the pump instead of overflowing and the
 *       down/up pair is never merged;
 *     - every device has its own per-round budget, a step delivers at
 *       most 256 items and the delay is 0 while items remain;
 *     - a static view that lost the owner stops the delivery even when
 *       nothing was ever flushed;
 *     - the callbacks run inside step only; dispatch never calls LVGL.
 */
#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include "gui_test_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uapi/mouse.h>
#include <gui_pool_private.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>

/* ── 记录用的回调 ─────────────────────────────────────────────── */

#define MAX_LOGGED 64

typedef struct {
    gui_key_event_t events[MAX_LOGGED];
    int count;
} key_log_t;

typedef struct {
    gui_pointer_event_t events[MAX_LOGGED];
    int count;
} pointer_log_t;

static bool record_key(const gui_key_event_t *event, void *userdata)
{
    key_log_t *log = (key_log_t *)userdata;
    if (log->count < MAX_LOGGED) {
        log->events[log->count] = *event;
    }
    log->count++;
    return false;   /* 不消费：事件继续进入控件路径 */
}

static void record_pointer(const gui_pointer_event_t *event, void *userdata)
{
    pointer_log_t *log = (pointer_log_t *)userdata;
    if (log->count < MAX_LOGGED) {
        log->events[log->count] = *event;
    }
    log->count++;
}

/* ── LVGL hook 的失败注入包装（产品链接仍然是真实 hook） ───────── */

/* platform.c 的 OS01_HOST_TEST 断言注入点：本用例不篡改帧头，但符号必须存在。 */
bool g_gui_test_tamper_header = false;

/* ── 辅助 ─────────────────────────────────────────────────────── */

static void push_mouse(gui_test_device_t *dev, uint8_t buttons, int16_t dx, int16_t dy,
                       int8_t wheel)
{
    mouse_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.buttons = buttons;
    ev.wheel = wheel;
    ev.dx = dx;
    ev.dy = dy;
    gui_test_device_add_data(dev, &ev, sizeof(ev));
}

/* 反复投递同一个 make/break 对，产生 n 个按键边沿事件。 */
static void push_key_pairs(gui_test_device_t *dev, uint8_t make, uint8_t brk, int n)
{
    uint8_t buf[1024];
    size_t len = 0;
    for (int i = 0; i < n && len + 2 <= sizeof(buf); i++) {
        buf[len++] = make;
        buf[len++] = brk;
    }
    gui_test_device_add_data(dev, buf, len);
    gui_test_device_add_op(dev, 0, len);
}

/* ── 1. 生命周期 ──────────────────────────────────────────────── */

static void test_lifecycle_create_and_destroy(void)
{
    gui_test_reset();

    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    uint32_t opens_before = g_gui_test_counts.open;
    uint32_t fd_closes_before = g_gui_test_counts.fd_close;
    uint32_t mmaps_before = g_gui_test_counts.mmap;
    uint32_t munmaps_before = g_gui_test_counts.munmap;

    gui_input_config_t cfg = {
        .mode = GUI_INPUT_DEVICES,
        .require_mouse = false,
    };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    /* 两个设备都被打开，且都是 O_RDONLY|O_NONBLOCK（分别记录，互不覆盖）。 */
    assert_eq(opens_before + 2, g_gui_test_counts.open);
    assert_eq(O_RDONLY | O_NONBLOCK, g_gui_test_kbd_open_flags);
    assert_eq(O_RDONLY | O_NONBLOCK, g_gui_test_mouse_open_flags);

    /* 租约已绑定。 */
    assert_eq(1, g_gui_test_counts.bind);

    assert_true(gui_input_has_mouse(input));

    struct pollfd fds[2];
    int n = gui_input_get_pollfds(input, fds);
    assert_eq(2, n);
    assert_eq(GUI_TEST_KEYBOARD_FD, fds[0].fd);
    assert_eq(GUI_TEST_MOUSE_FD, fds[1].fd);
    assert_eq(POLLIN, fds[0].events);
    assert_eq(POLLIN, fds[1].events);
    assert_eq(0, fds[0].revents);
    assert_eq(0, fds[1].revents);

    /* 销毁：解绑租约、关闭两个设备。 */
    gui_input_destroy(input);
    assert_eq(1, g_gui_test_counts.unbind);
    assert_eq(fd_closes_before + 2, g_gui_test_counts.fd_close);

    /* 输入对象不使用 mmap：映射净计数不变。 */
    assert_eq(mmaps_before, g_gui_test_counts.mmap);
    assert_eq(munmaps_before, g_gui_test_counts.munmap);

    gui_platform_destroy(platform);
}

static void test_lifecycle_rollback_each_stage(void)
{
    /* (a) 打开键盘失败：errno 原样透传，没有 fd 泄漏，没有租约。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        uint32_t opens_before = g_gui_test_counts.open;
        g_gui_test_kbd_open_fails = true;
        g_gui_test_kbd_open_errno = ENOENT;

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(ENOENT, errno);
        assert_eq(opens_before, g_gui_test_counts.open);
        assert_eq(0, g_gui_test_counts.bind);

        g_gui_test_kbd_open_fails = false;
        gui_platform_destroy(platform);
    }

    /* (b) 分配失败：已打开的设备必须被关闭。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        uint32_t opens_before = g_gui_test_counts.open;
        uint32_t closes_before = g_gui_test_counts.fd_close;
        uint32_t mmaps_before = g_gui_test_counts.mmap;
        uint32_t munmaps_before = g_gui_test_counts.munmap;

        g_gui_test_fail_calloc = true;
        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(ENOMEM, errno);
        assert_eq(opens_before + 2, g_gui_test_counts.open);
        assert_eq(closes_before + 2, g_gui_test_counts.fd_close);
        assert_eq(0, g_gui_test_counts.bind);
        assert_eq(mmaps_before, g_gui_test_counts.mmap);
        assert_eq(munmaps_before, g_gui_test_counts.munmap);

        g_gui_test_fail_calloc = false;
        gui_platform_destroy(platform);
    }

    /* (c) acquire 失败：errno 透传，设备关闭，没有租约。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        uint32_t closes_before = g_gui_test_counts.fd_close;
        uint32_t releases_before = g_gui_test_counts.release;
        uint32_t mmaps_before = g_gui_test_counts.mmap;
        uint32_t munmaps_before = g_gui_test_counts.munmap;

        g_gui_test_fail_acquire_errno = EACCES;
        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(EACCES, errno);
        assert_eq(closes_before + 2, g_gui_test_counts.fd_close);
        assert_eq(0, g_gui_test_counts.bind);
        /* 没有取得所有权：不释放平台原有的显示所有权。 */
        assert_eq(releases_before, g_gui_test_counts.release);
        assert_eq(mmaps_before, g_gui_test_counts.mmap);
        assert_eq(munmaps_before, g_gui_test_counts.munmap);

        g_gui_test_fail_acquire_errno = 0;
        gui_platform_destroy(platform);
    }

    /* (d) bind 失败：已经取得的视图必须被 release。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        uint32_t closes_before = g_gui_test_counts.fd_close;
        uint32_t releases_before = g_gui_test_counts.release;
        uint32_t mmaps_before = g_gui_test_counts.mmap;
        uint32_t munmaps_before = g_gui_test_counts.munmap;

        g_gui_test_fail_bind_errno = EBUSY;
        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(EBUSY, errno);
        assert_eq(closes_before + 2, g_gui_test_counts.fd_close);
        assert_eq(0, g_gui_test_counts.bind);
        assert_eq(releases_before + 1, g_gui_test_counts.release);
        assert_eq(mmaps_before, g_gui_test_counts.mmap);
        assert_eq(munmaps_before, g_gui_test_counts.munmap);

        g_gui_test_fail_bind_errno = 0;
        gui_platform_destroy(platform);
    }


}

static void test_lifecycle_mouse_degradation(void)
{
    /* ENOENT + require_mouse == false → keyboard-only。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        g_gui_test_mouse_open_fails = true;
        g_gui_test_mouse_open_errno = ENOENT;

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);
        assert_false(gui_input_has_mouse(input));

        struct pollfd fds[2];
        assert_eq(1, gui_input_get_pollfds(input, fds));
        assert_eq(GUI_TEST_KEYBOARD_FD, fds[0].fd);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* ENODEV + require_mouse == false → keyboard-only。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        g_gui_test_mouse_open_fails = true;
        g_gui_test_mouse_open_errno = ENODEV;

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);
        assert_false(gui_input_has_mouse(input));

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* 其他错误不得被静默忽略。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        g_gui_test_mouse_open_fails = true;
        g_gui_test_mouse_open_errno = EACCES;

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(EACCES, errno);

        gui_platform_destroy(platform);
    }

    /* require_mouse == true 时鼠标缺失即创建失败。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        g_gui_test_mouse_open_fails = true;
        g_gui_test_mouse_open_errno = ENOENT;

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = true };
        errno = 0;
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_null(input);
        assert_eq(ENOENT, errno);

        gui_platform_destroy(platform);
    }
}

static void test_lifecycle_second_create_is_ebusy(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *first = gui_input_create(platform, &cfg);
    assert_not_null(first);

    errno = 0;
    gui_input_t *second = gui_input_create(platform, &cfg);
    assert_null(second);
    assert_eq(EBUSY, errno);

    /* 第二次创建不得打扰第一个：租约仍然只有一份，fd 仍然有效。 */
    assert_eq(1, g_gui_test_counts.bind);
    struct pollfd fds[2];
    assert_eq(2, gui_input_get_pollfds(first, fds));

    gui_input_destroy(first);
    gui_platform_destroy(platform);
}

static void test_lifecycle_synthetic_and_mode_rules(void)
{
    /* 离屏平台 + 合成输入：不打开任何设备，不占 gfx 租约。 */
    gui_test_reset();
    gui_config_t off = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 200 };
    gui_platform_t *platform = gui_platform_create(&off);
    assert_not_null(platform);

    uint32_t opens_before = g_gui_test_counts.open;
    gui_input_config_t cfg = { .mode = GUI_INPUT_SYNTHETIC, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);
    assert_eq(opens_before, g_gui_test_counts.open);
    assert_eq(0, g_gui_test_counts.bind);
    assert_false(gui_input_has_mouse(input));

    struct pollfd fds[2];
    assert_eq(0, gui_input_get_pollfds(input, fds));
    assert_eq(0, gui_input_dispatch(input, NULL, 0));

    gui_input_destroy(input);
    gui_platform_destroy(platform);

    /* 组合错误：离屏平台不允许真实设备。 */
    {
        gui_test_reset();
        gui_platform_t *off2 = gui_platform_create(&off);
        assert_not_null(off2);
        gui_input_config_t devices = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        errno = 0;
        gui_input_t *bad = gui_input_create(off2, &devices);
        assert_null(bad);
        assert_eq(EINVAL, errno);
        gui_platform_destroy(off2);
    }

    /* 组合错误：屏幕平台不允许合成输入。 */
    {
        gui_test_reset();
        gui_platform_t *on = gui_platform_create(NULL);
        assert_not_null(on);
        gui_input_config_t synthetic = { .mode = GUI_INPUT_SYNTHETIC, .require_mouse = false };
        errno = 0;
        gui_input_t *bad = gui_input_create(on, &synthetic);
        assert_null(bad);
        assert_eq(EINVAL, errno);
        gui_platform_destroy(on);
    }
}

static void test_lifecycle_failed_create_keeps_previous_owner(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    /* 平台先取得显示所有权（一次失败的 present 会触发 acquire）。 */
    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);
    assert_eq(1, g_gui_test_counts.acquire);
    gui_input_destroy(input);
    /* 销毁输入不释放平台仍拥有的 gfx。 */
    assert_eq(0, g_gui_test_counts.release);

    uint32_t releases_before = g_gui_test_counts.release;

    /* 这次创建在 bind 阶段失败：平台原有的显示所有权不得被释放。 */
    g_gui_test_fail_bind_errno = ESTALE;
    errno = 0;
    gui_input_t *failed = gui_input_create(platform, &cfg);
    assert_null(failed);
    assert_eq(ESTALE, errno);
    assert_eq(releases_before, g_gui_test_counts.release);

    g_gui_test_fail_bind_errno = 0;
    gui_platform_destroy(platform);
}

/*
 * Caps 植入的三个用例，各自证明**不同**的事实：
 *
 *  1. test_caps_seeding_converts_kernel_caps_bit
 *     租约 UAPI 的快照是 **bit0 = Caps Lock**（uapi/gfx.h；内核
 *     fb_state.c:864 只可能给出 0 或 1）。这个用例用内核**唯一可能**
 *     产生的 “Caps 开” 值 0x1，断言种子被正确折算成公开位序的
 *     GUI_MOD_CAPS（1 << 6）。
 *     这是唯一能咬住“位序折算”的用例：naive 实现
 *     `seed = initial_modifiers & GUI_MOD_CAPS` 在 0x1 上得到 0x00
 *     （Caps 丢失，字母全变小写），而折算实现得到 0x40。
 *
 *  2. test_caps_seeding_drops_aggregate_modifier_bits
 *     快照被设成内核**不可能**产生的 0xFFFFFFFF（聚合位全开）。它证明的
 *     只有一件事：聚合的 Shift/Ctrl/Alt 位**没有**被转发给解码器
 *     （若原样转发，LSHIFT 会被植入 → 字母变成 'a' 而不是 'A'）。
 *     它**不能**证明位序折算（naive 实现在这个取值上与折算实现结果相同）。
 *
 *  3. test_caps_seeding_absent_caps_stays_lowercase
 *     快照为 0：Caps 不被植入，同样的字节产生小写字母。
 */

static void test_caps_seeding_converts_kernel_caps_bit(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    /* 内核唯一的 “Caps 开” 取值：UAPI bit0。 */
    g_gui_test_bind_initial_modifiers = 0x1u;

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    /* 'a' 的 make 字节。 */
    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);

    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(0, log.count);

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, log.count);

    /* UAPI 的 bit0 被折算成公开位序的 GUI_MOD_CAPS：字母是 Shift XOR Caps。 */
    assert_eq(GUI_MOD_CAPS, log.events[0].modifiers);
    assert_eq('A', log.events[0].codepoint);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_caps_seeding_drops_aggregate_modifier_bits(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    /* 聚合位全开（内核不会产生这个值）：只用来证明它们没有被转发。 */
    g_gui_test_bind_initial_modifiers = 0xFFFFFFFFu;

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);

    assert_eq(0, gui_input_dispatch(input, NULL, 0));

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, log.count);

    /* 只有 Caps 被植入：Shift 绝不能出现（否则字母会是 'a'）。 */
    assert_eq(GUI_MOD_CAPS, log.events[0].modifiers);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_LSHIFT);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_RSHIFT);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_LCTRL);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_RCTRL);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_LALT);
    assert_eq(0, log.events[0].modifiers & GUI_MOD_RALT);
    assert_eq('A', log.events[0].codepoint);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_caps_seeding_absent_caps_stays_lowercase(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    g_gui_test_bind_initial_modifiers = 0;

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);

    assert_eq(0, gui_input_dispatch(input, NULL, 0));

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, log.count);
    assert_eq(0, log.events[0].modifiers);
    assert_eq('a', log.events[0].codepoint);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

/* ── 2. 泵与平台 ──────────────────────────────────────────────── */

static void test_pump_read_errors(void)
{
    /* 鼠标读出 7 字节（不是 8 的倍数）→ EIO。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        uint8_t junk[7];
        memset(junk, 0, sizeof(junk));
        gui_test_device_add_data(&g_gui_test_mouse, junk, sizeof(junk));
        gui_test_device_add_op(&g_gui_test_mouse, 0, sizeof(junk));

        errno = 0;
        assert_eq(-1, gui_input_dispatch(input, NULL, 0));
        assert_eq(EIO, errno);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* EINTR / EAGAIN / 旧路径的空读 0：都不算错误。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        /* 第一次读被中断：不是错误（errno 在成功之后无意义）。 */
        gui_test_device_add_op(&g_gui_test_keyboard, EINTR, 0);
        assert_eq(0, gui_input_dispatch(input, NULL, 0));

        /* 第二次读没有数据（EAGAIN）。 */
        gui_test_device_add_op(&g_gui_test_keyboard, EAGAIN, 0);
        assert_eq(0, gui_input_dispatch(input, NULL, 0));

        /* 第三次是旧 NORMAL 路径的空读 0：不是永久 EOF。 */
        gui_test_device_add_op(&g_gui_test_keyboard, 0, 0);
        assert_eq(0, gui_input_dispatch(input, NULL, 0));

        /* 之后仍然可以读到数据：空读没有把设备当作 EOF。 */
        uint8_t make_a = 0x1E;
        gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
        gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);

        key_log_t log;
        memset(&log, 0, sizeof(log));
        gui_input_set_key_handler(input, record_key, &log);

        assert_eq(0, gui_input_dispatch(input, NULL, 0));
        uint32_t delay = 0;
        assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
        assert_eq(1, log.count);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }
}

static void test_pump_short_read_carries_prefix(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    /* E0 前缀与 1D 分两次到达：前缀必须被保留。 */
    uint8_t prefix = 0xE0;
    uint8_t ctrl = 0x1D;
    gui_test_device_add_data(&g_gui_test_keyboard, &prefix, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    gui_test_device_add_data(&g_gui_test_keyboard, &ctrl, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));

    assert_eq(1, log.count);
    assert_eq(GUI_KEY_DOWN, log.events[0].action);
    assert_eq(0x11D, log.events[0].physical_key);   /* E0 1D = 右 Ctrl */
    assert_eq(GUI_MOD_RCTRL, log.events[0].modifiers);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_pump_poll_flags_map_to_errors(void)
{
    /* POLLERR → 一次非阻塞读取得内核锁存的原因（EOVERFLOW）。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        struct pollfd fds[2];
        int n = gui_input_get_pollfds(input, fds);
        assert_eq(2, n);
        fds[0].revents = POLLERR;

        gui_test_device_add_op(&g_gui_test_keyboard, EOVERFLOW, 0);

        errno = 0;
        assert_eq(-1, gui_input_dispatch(input, fds, n));
        assert_eq(EOVERFLOW, errno);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* POLLHUP → ESTALE。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        struct pollfd fds[2];
        int n = gui_input_get_pollfds(input, fds);
        fds[0].revents = POLLHUP;

        errno = 0;
        assert_eq(-1, gui_input_dispatch(input, fds, n));
        assert_eq(ESTALE, errno);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* POLLNVAL → 直接 EBADF（不依赖 poll 标志的区分度）。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        struct pollfd fds[2];
        int n = gui_input_get_pollfds(input, fds);
        fds[0].revents = POLLNVAL;

        errno = 0;
        assert_eq(-1, gui_input_dispatch(input, fds, n));
        assert_eq(EBADF, errno);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }

    /* 不是本对象的 fd → EINVAL。 */
    {
        gui_test_reset();
        gui_platform_t *platform = gui_platform_create(NULL);
        assert_not_null(platform);

        gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);

        struct pollfd fds[2];
        fds[0].fd = 4242;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        errno = 0;
        assert_eq(-1, gui_input_dispatch(input, fds, 1));
        assert_eq(EINVAL, errno);

        gui_input_destroy(input);
        gui_platform_destroy(platform);
    }
}

static void test_pump_budgets_and_fifo_capacity(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    /* 1024 字节 = 512 个边沿事件。 */
    push_key_pairs(&g_gui_test_keyboard, 0x1E, 0x9E, 512);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    /* 第一轮：键盘预算 256 字节。 */
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(256, gui_test_device_consumed(&g_gui_test_keyboard));

    /* 第二轮：再读 256 字节，FIFO 达到 512 项。 */
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(512, gui_test_device_consumed(&g_gui_test_keyboard));

    /* 第三轮：FIFO 已满 → 停止读取，不产生假溢出。 */
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(512, gui_test_device_consumed(&g_gui_test_keyboard));

    /* 一次 step 最多投递 256 项，余项让等待时间为 0。 */
    uint32_t delay = 12345;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(256, log.count);
    assert_eq(0, delay);

    gui_input_destroy(input);
    gui_platform_destroy(platform);

    /* 鼠标预算：每轮最多 64 个事件。 */
    gui_test_reset();
    platform = gui_platform_create(NULL);
    assert_not_null(platform);

    input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    for (int i = 0; i < 100; i++) {
        push_mouse(&g_gui_test_mouse, 0, 1, 0, 0);
    }
    gui_test_device_add_op(&g_gui_test_mouse, 0, 100 * 8);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(64 * 8, gui_test_device_consumed(&g_gui_test_mouse));

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_pump_down_up_not_merged(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    /* 同一轮里到达的按下与释放都必须送达。 */
    uint8_t make_a = 0x1E;
    uint8_t break_a = 0x9E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_data(&g_gui_test_keyboard, &break_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 2);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));

    assert_eq(2, log.count);
    assert_eq(GUI_KEY_DOWN, log.events[0].action);
    assert_eq(GUI_KEY_UP, log.events[1].action);
    assert_eq(log.events[0].physical_key, log.events[1].physical_key);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_pump_queued_snapshot_travels_with_event(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    /* 'a' 先按下，Ctrl 后按下：'a' 的快照是**它入队时**的状态。 */
    uint8_t seq[2] = { 0x1E, 0x1D };   /* make 'a'，make 左 Ctrl */
    gui_test_device_add_data(&g_gui_test_keyboard, seq, sizeof(seq));
    gui_test_device_add_op(&g_gui_test_keyboard, 0, sizeof(seq));

    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));

    assert_eq(2, log.count);
    /* 'a' 入队时 Ctrl 还没有按下：快照不得被解码器的当前状态覆盖。 */
    assert_eq(0, log.events[0].modifiers);
    assert_eq('a', log.events[0].codepoint);
    /* Ctrl 的快照带上自己的位。 */
    assert_eq(GUI_MOD_LCTRL, log.events[1].modifiers);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_pump_queued_ctrl_cancels_current_key(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    uint32_t delay = 0;

    /* 第一步：'a' 按下并成为活动物理键。 */
    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, log.count);
    assert_eq(0x1Eu, input->dispatch.active_physical);

    /* 第二步：排队的 Ctrl DOWN 取消当前活动键。 */
    uint8_t make_ctrl = 0x1D;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_ctrl, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(2, log.count);
    assert_eq(GUI_MOD_LCTRL, log.events[1].modifiers);
    assert_eq(0u, input->dispatch.active_physical);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_lvgl_release_identity_is_guarded(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    uint32_t delay = 0;
    const uint8_t make_a = 0x1E;
    const uint8_t make_b = 0x30;
    const uint8_t break_a = 0x9E;
    const uint8_t break_b = 0xB0;

    /* 1) press 'a' */
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, log.count);
    assert_eq(0x1Eu, input->dispatch.active_physical);

    /* 2) press 'b'（重叠：'a' 仍然按住）→ 活动键切换到 'b' */
    gui_test_device_add_data(&g_gui_test_keyboard, &make_b, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(2, log.count);
    assert_eq(0x30u, input->dispatch.active_physical);

    /* 3) release 'a'：与当前活动键（'b'）物理身份不匹配，不得释放 'b' */
    gui_test_device_add_data(&g_gui_test_keyboard, &break_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(3, log.count);
    assert_eq(0x30u, input->dispatch.active_physical);

    /* 4) release 'b'：匹配活动键，正确释放 */
    gui_test_device_add_data(&g_gui_test_keyboard, &break_b, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(4, log.count);
    assert_eq(0u, input->dispatch.active_physical);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_platform_callbacks_only_inside_step(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t klog;
    pointer_log_t plog;
    memset(&klog, 0, sizeof(klog));
    memset(&plog, 0, sizeof(plog));
    gui_input_set_key_handler(input, record_key, &klog);
    gui_input_set_pointer_handler(input, record_pointer, &plog);

    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    push_mouse(&g_gui_test_mouse, 0x01, 5, 7, 0);
    gui_test_device_add_op(&g_gui_test_mouse, 0, 8);

    /* dispatch 只读入队：不调用任何回调，也不触碰 LVGL。 */
    assert_eq(0, gui_input_dispatch(input, NULL, 0));
    assert_eq(0, klog.count);
    assert_eq(0, plog.count);

    uint16_t key_before = input->dispatch.active_physical;
    assert_eq(0u, key_before);

    /* 回调只在 step 内执行。 */
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(platform, &delay));
    assert_eq(1, klog.count);
    assert_eq(1, plog.count);
    assert_eq('a', klog.events[0].codepoint);
    assert_eq(1, plog.events[0].buttons);
    assert_eq(1, plog.events[0].changed_buttons);
    assert_true(input->dispatch.active_physical != key_before);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_platform_lost_owner_stops_delivery(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    key_log_t log;
    memset(&log, 0, sizeof(log));
    gui_input_set_key_handler(input, record_key, &log);

    uint8_t make_a = 0x1E;
    gui_test_device_add_data(&g_gui_test_keyboard, &make_a, 1);
    gui_test_device_add_op(&g_gui_test_keyboard, 0, 1);
    assert_eq(0, gui_input_dispatch(input, NULL, 0));

    /* 画面静止（没有 flush / present）时失去前台所有权。 */
    g_gui_test_display_flags = 0;

    uint32_t delay = 0;
    errno = 0;
    gui_status_t status = gui_platform_step(platform, &delay);
    assert_eq(GUI_STATUS_LOST_OWNERSHIP, status);
    assert_eq(EACCES, errno);

    /* 交付被终止：没有任何事件到达应用。 */
    assert_eq(0, log.count);

    /* 终止态下输入已经停止：不再提供可 poll 的 fd。 */
    struct pollfd fds[2];
    errno = 0;
    assert_eq(-1, gui_input_get_pollfds(input, fds));
    assert_eq(EACCES, errno);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_platform_input_error_enters_terminal_path(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    gui_input_t *input = gui_input_create(platform, &cfg);
    assert_not_null(input);

    uint32_t closes_before = g_gui_test_counts.fd_close;
    uint32_t unbinds_before = g_gui_test_counts.unbind;
    uint32_t releases_before = g_gui_test_counts.release;

    /* 读错误 EACCES → LOST_OWNERSHIP。 */
    gui_test_device_add_op(&g_gui_test_keyboard, EACCES, 0);
    errno = 0;
    assert_eq(-1, gui_input_dispatch(input, NULL, 0));
    assert_eq(EACCES, errno);

    uint32_t delay = 0;
    errno = 0;
    gui_status_t status = gui_platform_step(platform, &delay);
    assert_eq(GUI_STATUS_LOST_OWNERSHIP, status);
    assert_eq(EACCES, errno);

    /* 终止清理：先停输入（解绑 + 关闭 fd），再释放显示。 */
    assert_eq(unbinds_before + 1, g_gui_test_counts.unbind);
    assert_eq(closes_before + 2, g_gui_test_counts.fd_close);
    assert_eq(releases_before + 1, g_gui_test_counts.release);

    gui_input_destroy(input);
    gui_platform_destroy(platform);
}

static void test_create_destroy_cycles_return_to_baseline(void)
{
    gui_test_reset();
    gui_platform_t *platform = gui_platform_create(NULL);
    assert_not_null(platform);

    gui_pool_stats_t pool_before;
    gui_platform_pool_stats(platform, &pool_before);
    uint32_t opens_before = g_gui_test_counts.open;
    uint32_t closes_before = g_gui_test_counts.fd_close;
    uint32_t binds_before = g_gui_test_counts.bind;
    uint32_t unbinds_before = g_gui_test_counts.unbind;

    gui_input_config_t cfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };

    for (int i = 0; i < 100; i++) {
        gui_input_t *input = gui_input_create(platform, &cfg);
        assert_not_null(input);
        gui_input_destroy(input);
    }

    /* 原生输入销毁后平台池可用量与挂载指针回到基线。 */
    gui_pool_stats_t pool_after;
    gui_platform_pool_stats(platform, &pool_after);
    assert_eq(pool_before.free_bytes, pool_after.free_bytes);
    assert_null(platform->input);

    /* fd 与租约一一对应。 */
    assert_eq(opens_before + 200, g_gui_test_counts.open);
    assert_eq(closes_before + 200, g_gui_test_counts.fd_close);
    assert_eq(binds_before + 100, g_gui_test_counts.bind);
    assert_eq(unbinds_before + 100, g_gui_test_counts.unbind);

    gui_platform_destroy(platform);
}

/*
 * The gfx input wrappers must intercept ONLY the handle the mock issued.
 *
 * The open/read/close wrappers already follow that rule (they hand every
 * other fd back to __real_*).  The gfx half used to ignore the handle
 * entirely, so an UNREGISTERED handle was bound "successfully" — a false
 * positive that can mask a real bug.  The delegation path is now
 * observable: an unregistered handle reaches the real implementation (the
 * local "no gfx device" model) and fails with ENODEV, while the mock
 * counters stay untouched.
 */
static void test_gfx_input_wrappers_only_intercept_the_registered_handle(void)
{
    gui_test_reset();

    /* The mock issues exactly ONE gfx handle: that is the registered one. */
    gfx_handle_t *registered = gfx_open(0, 0, 64, 64);
    assert_not_null(registered);

    /* Any other non-NULL handle is NOT registered. */
    static int foreign = 0;
    gfx_handle_t *foreign_handle = (gfx_handle_t *)&foreign;

    uint32_t binds_before = g_gui_test_counts.bind;
    uint32_t unbinds_before = g_gui_test_counts.unbind;
    uint32_t states_before = g_gui_test_counts.display_state;

    gfx_input_state_t state;
    memset(&state, 0, sizeof(state));
    gfx_display_state_t dstate;
    memset(&dstate, 0, sizeof(dstate));

    /* The delegation path: the real implementation answers, and it must
     * not look like a success. */
    errno = 0;
    assert_eq(-1, gfx_bind_input(foreign_handle, 3, 4, &state));
    assert_eq(ENODEV, errno);
    errno = 0;
    assert_eq(-1, gfx_unbind_input(foreign_handle));
    assert_eq(ENODEV, errno);
    errno = 0;
    assert_eq(-1, gfx_get_display_state(foreign_handle, &dstate));
    assert_eq(ENODEV, errno);

    /* The mock did NOT intercept the unregistered handle. */
    assert_eq(binds_before, g_gui_test_counts.bind);
    assert_eq(unbinds_before, g_gui_test_counts.unbind);
    assert_eq(states_before, g_gui_test_counts.display_state);

    /* The registered path is unchanged: it still succeeds and counts. */
    errno = 0;
    assert_eq(0, gfx_bind_input(registered, 3, 4, &state));
    assert_eq(binds_before + 1, g_gui_test_counts.bind);
    assert_eq(g_gui_test_bind_generation, state.generation);
    errno = 0;
    assert_eq(0, gfx_get_display_state(registered, &dstate));
    assert_eq(states_before + 1, g_gui_test_counts.display_state);
    errno = 0;
    assert_eq(0, gfx_unbind_input(registered));
    assert_eq(unbinds_before + 1, g_gui_test_counts.unbind);
}

/* ══ Section 4: gui_input_lvgl ══ */
/*
 * test_gui_input_lvgl.c — 原生输入分发、焦点导航、软件重复、指针拖拽、滚轮与光标集成测试
 */

#include "gui_test_runtime.h"

#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui/gui_resource.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>


typedef struct {
    gui_platform_t *platform;
    gui_input_t    *input;
    gui_widget_t    root;
    uint32_t        width;
    uint32_t        height;
} fx_t;

static void fx_create(fx_t *fx, uint32_t w, uint32_t h, bool offscreen)
{
    memset(fx, 0, sizeof(*fx));
    gui_test_reset();
    gui_test_set_now(1000);

    gui_config_t pcfg = {
        .mode = offscreen ? GUI_MODE_OFFSCREEN : GUI_MODE_ONSCREEN,
        .width = offscreen ? w : 0,
        .height = offscreen ? h : 0,
        .buffer_lines = 40,
    };
    fx->platform = gui_platform_create(&pcfg);
    assert_not_null(fx->platform);
    fx->width = gui_platform_get_width(fx->platform);
    fx->height = gui_platform_get_height(fx->platform);

    gui_input_config_t icfg = {
        .mode = GUI_INPUT_SYNTHETIC,
        .require_mouse = false,
    };
    fx->input = gui_input_create(fx->platform, &icfg);
    assert_not_null(fx->input);

    assert_eq(0, gui_widget_create(fx->platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &fx->root));
}

static void fx_destroy(fx_t *fx)
{
    gui_input_destroy(fx->input);
    gui_platform_destroy(fx->platform);
    memset(fx, 0, sizeof(*fx));
}

static void fx_step(fx_t *fx, uint32_t advance_ms, uint32_t *out_delay)
{
    if (advance_ms > 0) {
        gui_test_advance_now(advance_ms);
    }
    uint32_t d = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(fx->platform, &d));
    if (out_delay) {
        *out_delay = d;
    }
}

static void fx_key_raw(fx_t *fx, uint8_t scancode, bool extended)
{
    uint8_t buf[2];
    size_t len = 0;
    if (extended) {
        buf[len++] = 0xE0;
    }
    buf[len++] = scancode;
    assert_eq(0, gui_input_test_feed_keybytes(fx->input, buf, len));
}

static void fx_key_tap(fx_t *fx, uint8_t make, bool extended)
{
    fx_key_raw(fx, make, extended);
    fx_step(fx, 10, NULL);
    fx_key_raw(fx, (uint8_t)(make | 0x80u), extended);
    fx_step(fx, 10, NULL);
}

static void fx_mouse(fx_t *fx, uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel)
{
    mouse_event_t ev = { .dx = dx, .dy = dy, .buttons = buttons, .wheel = wheel };
    assert_eq(0, gui_input_test_feed_mouse(fx->input, &ev, 1));
}

static void fx_move_to(fx_t *fx, int32_t tx, int32_t ty, uint8_t buttons)
{
    int32_t cx = fx->input->dispatch.cursor_x;
    int32_t cy = fx->input->dispatch.cursor_y;
    int32_t dx = tx - cx;
    int32_t dy = ty - cy;
    fx_mouse(fx, buttons, (int16_t)dx, (int16_t)dy, 0);
    fx_step(fx, 10, NULL);
}

static gui_widget_t make_widget(fx_t *fx, gui_widget_t parent, gui_widget_kind_t kind,
                                int32_t x, int32_t y, int32_t w, int32_t h)
{
    gui_widget_t wid = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(fx->platform, parent, kind, &wid));
    gui_geometry_t g = { .x = x, .y = y, .width = GUI_SIZE_PX(w), .height = GUI_SIZE_PX(h) };
    assert_eq(0, gui_widget_set_geometry(fx->platform, wid, &g));
    return wid;
}

typedef struct {
    int activate_count;
    int value_count;
    gui_widget_t last_widget;
} ev_probe_t;

static void probe_handler(const gui_event_t *ev, void *ud)
{
    ev_probe_t *p = (ev_probe_t *)ud;
    if (!p || !ev) {
        return;
    }
    p->last_widget = ev->target;
    if (ev->kind == GUI_EVENT_ACTIVATE) {
        p->activate_count++;
    } else if (ev->kind == GUI_EVENT_VALUE_CHANGED) {
        p->value_count++;
    }
}

typedef struct {
    int count;
    bool consume;
    uint16_t consume_physical;
} key_hook_t;

static bool hook_key_cb(const gui_key_event_t *ev, void *ud)
{
    key_hook_t *h = (key_hook_t *)ud;
    h->count++;
    if (h->consume && (h->consume_physical == 0 || ev->physical_key == h->consume_physical)) {
        return true;
    }
    return false;
}

typedef struct {
    int count;
    uint8_t last_buttons;
    uint8_t last_changed;
} ptr_hook_t;

static void hook_ptr_cb(const gui_pointer_event_t *ev, void *ud)
{
    ptr_hook_t *p = (ptr_hook_t *)ud;
    p->count++;
    p->last_buttons = ev->buttons;
    p->last_changed = ev->changed_buttons;
}

/* ── 1. 焦点导航与像素可观测焦点环 ──────────────────────────────── */

static void test_tab_cycles_and_skips_hidden_disabled(void)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t a = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 10, 10, 80, 30);
    gui_widget_t b = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 100, 10, 80, 30);
    gui_widget_t c = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 190, 10, 80, 30);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    fx_step(&fx, 10, NULL);

    gui_widget_t cur = GUI_WIDGET_NONE;
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    /* Tab: a -> b -> c -> a */
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(b.id, cur.id);

    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(c.id, cur.id);

    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    /* Hide b -> Tab skips b and lands on c */
    assert_eq(0, gui_widget_set_visible(fx.platform, b, false));
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(c.id, cur.id);

    /* Shift+Tab goes back to a */
    fx_key_raw(&fx, 0x2A, false);
    fx_step(&fx, 10, NULL);
    fx_key_tap(&fx, 0x0F, false);
    fx_key_raw(&fx, 0xAA, false);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    fx_destroy(&fx);
}

static void test_focus_outline_is_pixel_observable(void)
{
    fx_t fx;
    fx_create(&fx, 240, 120, true);

    gui_widget_t a = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 20, 80, 32);
    gui_widget_t b = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 120, 20, 80, 32);
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    fx_step(&fx, 10, NULL);

    /* Focused primary button switches fill to primary_container while keeping 2px primary ring */
    uint32_t primary = gui_theme_colors()->primary;
    uint32_t pcont = gui_theme_colors()->primary_container;
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 60, 20));
    assert_eq(pcont, gui_platform_get_pixel(fx.platform, 60, 36));
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 160, 36));

    /* Tab moves focus visual from a to b */
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 60, 36));
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 160, 20));
    assert_eq(pcont, gui_platform_get_pixel(fx.platform, 160, 36));

    fx_destroy(&fx);
}

/* ── 2. 文本输入、编辑键、软件重复与快捷键消费 ─────────────────────── */

static void test_repeat_400ms_then_40ms_and_deadline(void)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Press 'a' (0x1E) */
    fx_key_raw(&fx, 0x1E, false);
    uint32_t delay = 0;
    fx_step(&fx, 0, &delay);
    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("a", buf);

    /* Before 400ms: no repeat */
    fx_step(&fx, 390, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("a", buf);
    assert_true(delay <= 10);

    /* At 400ms: first repeat fires */
    fx_step(&fx, 10, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aa", buf);
    assert_true(delay <= 40);

    /* At +40ms: second repeat fires */
    fx_step(&fx, 40, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aaa", buf);

    /* Release 'a' stops repeat */
    fx_key_raw(&fx, 0x9E, false);
    fx_step(&fx, 10, NULL);
    fx_step(&fx, 200, NULL);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aaa", buf);

    fx_destroy(&fx);
}

static void test_consumed_shortcut_and_space_policy(void)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 70, 100, 36);
    ev_probe_t probe = { 0 };
    assert_eq(0, gui_widget_set_event_handler(fx.platform, btn, probe_handler, &probe));
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Consumed 'a' must neither insert nor repeat */
    key_hook_t kh = { .consume = true, .consume_physical = 0x1E };
    gui_input_set_key_handler(fx.input, hook_key_cb, &kh);

    fx_key_raw(&fx, 0x1E, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 500, NULL);
    fx_key_raw(&fx, 0x9E, false);
    fx_step(&fx, 10, NULL);

    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("", buf);
    gui_input_set_key_handler(fx.input, NULL, NULL);

    /* Space repeats in textinput */
    fx_key_raw(&fx, 0x39, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 400, NULL);
    fx_key_raw(&fx, 0xB9, false);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("  ", buf);

    /* Space activates button once on release (no repeat) */
    assert_eq(0, gui_focus_set(fx.input, btn));
    fx_key_raw(&fx, 0x39, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 500, NULL);
    assert_eq(0, probe.activate_count);
    fx_key_raw(&fx, 0xB9, false);
    fx_step(&fx, 10, NULL);
    assert_eq(1, probe.activate_count);

    fx_destroy(&fx);
}

static void test_editing_keys_in_textinput(void)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Type "ab" */
    fx_key_tap(&fx, 0x1E, false); /* a */
    fx_key_tap(&fx, 0x30, false); /* b */
    /* Left arrow (E0 4B), type 'x' (0x2D) -> "axb" */
    fx_key_tap(&fx, 0x4B, true);
    fx_key_tap(&fx, 0x2D, false);
    /* Home (E0 47), Delete (E0 53) -> "xb" */
    fx_key_tap(&fx, 0x47, true);
    fx_key_tap(&fx, 0x53, true);
    /* End (E0 4F), Backspace (0x0E) -> "x" */
    fx_key_tap(&fx, 0x4F, true);
    fx_key_tap(&fx, 0x0E, false);

    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("x", buf);

    /* Enter does NOT insert newline into single-line TEXTINPUT */
    fx_key_tap(&fx, 0x1C, false);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("x", buf);

    fx_destroy(&fx);
}

/* ── 3. 指针点击、边界夹紧、滑块拖拽、滚轮与光标 ───────────────────── */

static void test_pointer_click_clamp_slider_and_buttons(void)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 20, 100, 36);
    gui_widget_t slider = make_widget(&fx, fx.root, GUI_WIDGET_SLIDER, 20, 80, 200, 24);
    assert_eq(0, gui_slider_set_range(fx.platform, slider, 0, 100));
    assert_eq(0, gui_slider_set_value(fx.platform, slider, 20));

    ev_probe_t btn_probe = { 0 };
    ev_probe_t sl_probe = { 0 };
    assert_eq(0, gui_widget_set_event_handler(fx.platform, btn, probe_handler, &btn_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, slider, probe_handler, &sl_probe));
    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    assert_eq(0, gui_focus_register(fx.input, slider, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Left click on button activates once */
    fx_move_to(&fx, 60, 38, 0);
    fx_mouse(&fx, 0x01, 0, 0, 0);
    fx_mouse(&fx, 0x00, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(1, btn_probe.activate_count);

    /* Pointer delta extremes clamp to [0, width-1] x [0, height-1] */
    fx_mouse(&fx, 0, 30000, 30000, 0);
    fx_step(&fx, 10, NULL);
    assert_eq((int32_t)(fx.width - 1), fx.input->dispatch.cursor_x);
    assert_eq((int32_t)(fx.height - 1), fx.input->dispatch.cursor_y);

    fx_mouse(&fx, 0, -30000, -30000, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(0, fx.input->dispatch.cursor_x);
    assert_eq(0, fx.input->dispatch.cursor_y);

    /* Slider drag and release */
    fx_move_to(&fx, 120, 92, 0);
    fx_mouse(&fx, 0x01, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    int32_t v1 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v1));
    assert_true(v1 >= 40 && v1 <= 60);

    fx_move_to(&fx, 200, 92, 0x01);
    int32_t v2 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v2));
    assert_true(v2 > v1);

    /* Release stops dragging */
    fx_mouse(&fx, 0x00, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    fx_move_to(&fx, 40, 92, 0x00);
    int32_t v3 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v3));
    assert_eq(v2, v3);

    /* Right & middle buttons report to native handler without clicking */
    ptr_hook_t ph = { 0 };
    gui_input_set_pointer_handler(fx.input, hook_ptr_cb, &ph);
    fx_move_to(&fx, 60, 38, 0);
    fx_mouse(&fx, 0x02, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(0x02u, ph.last_buttons);
    assert_eq(0x02u, ph.last_changed);
    assert_eq(1, btn_probe.activate_count);

    fx_destroy(&fx);
}

static void test_hover_wheel_scroll_and_focus_preservation(void)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 10, 10, 80, 30);
    gui_widget_t box = make_widget(&fx, fx.root, GUI_WIDGET_CONTAINER, 10, 60, 200, 100);
    gui_scroll_t sc = { .vertical = true, .horizontal = false };
    assert_eq(0, gui_widget_set_scroll(fx.platform, box, &sc));

    /* Populate tall content inside scroll box */
    for (int i = 0; i < 6; i++) {
        (void)make_widget(&fx, box, GUI_WIDGET_LABEL, 8, i * 40, 160, 30);
    }

    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Moving pointer over scroll box does NOT steal keyboard focus */
    fx_move_to(&fx, 80, 100, 0);
    gui_widget_t cur = GUI_WIDGET_NONE;
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(btn.id, cur.id);

    /* Negative wheel (wheel-down) scrolls down; positive (wheel-up) scrolls back */
    int32_t sx = 0, sy = 0;
    fx_mouse(&fx, 0, 0, 0, -1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_true(sy > 0);

    fx_mouse(&fx, 0, 0, 0, 1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_eq(0, sy);

    /* Hidden scroll box ignores wheel */
    assert_eq(0, gui_widget_set_visible(fx.platform, box, false));
    fx_step(&fx, 10, NULL);
    fx_mouse(&fx, 0, 0, 0, -1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_eq(0, sy);

    fx_destroy(&fx);
}

static void test_cursor_icon_resource_and_rendering(void)
{
    const gui_bitmap_argb8888_t *icon = gui_cursor_icon_get();
    assert_not_null(icon);
    assert_eq(16u, icon->width);
    assert_eq(24u, icon->height);
    assert_not_null(icon->pixels);

    /* Verify cursor has transparent, opaque white, and opaque dark pixels */
    bool has_transparent = false;
    bool has_white = false;
    bool has_dark = false;
    for (uint32_t i = 0; i < icon->width * icon->height; i++) {
        uint32_t px = icon->pixels[i];
        uint32_t a = px >> 24;
        uint32_t rgb = px & 0x00FFFFFFu;
        if (a == 0u) {
            has_transparent = true;
        } else if (a == 255u && ((rgb >> 16) & 0xFFu) >= 200u && ((rgb >> 8) & 0xFFu) >= 200u && (rgb & 0xFFu) >= 200u) {
            has_white = true;
        } else if (a == 255u && rgb != 0x00FFFFFFu) {
            has_dark = true;
        }
    }
    assert_true(has_transparent);
    assert_true(has_white);
    assert_true(has_dark);

    /* Hotspot (0, 0) is opaque dark outline */
    assert_eq(0xFFu, icon->pixels[0] >> 24);

    /* Render cursor onto offscreen canvas and verify pixel changes */
    fx_t fx;
    fx_create(&fx, 120, 80, true);
    fx_move_to(&fx, 40, 30, 0);
    uint32_t px = gui_platform_get_pixel(fx.platform, 40, 30);
    assert_eq(icon->pixels[0] & 0x00FFFFFFu, px);
    fx_destroy(&fx);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_public_action_values_are_frozen, NULL, test_public_action_values_are_frozen, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_public_modifier_bits_are_frozen, NULL, test_public_modifier_bits_are_frozen, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_public_types_stay_native, NULL, test_public_types_stay_native, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ascii_translation_table, NULL, test_ascii_translation_table, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_modifier_keys_keep_distinct_identity, NULL, test_modifier_keys_keep_distinct_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_left_and_right_modifiers_are_independent, NULL, test_left_and_right_modifiers_are_independent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ctrl_and_alt_combinations_have_no_codepoint, NULL, test_ctrl_and_alt_combinations_have_no_codepoint, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_up_event_has_no_codepoint, NULL, test_up_event_has_no_codepoint, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_up_event_keeps_e0_identity, NULL, test_up_event_keeps_e0_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_repeated_make_produces_no_event, NULL, test_repeated_make_produces_no_event, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_caps_flips_only_on_down_edge, NULL, test_caps_flips_only_on_down_edge, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_printscreen_does_not_pollute_modifiers, NULL, test_printscreen_does_not_pollute_modifiers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pause_does_not_pollute_modifiers, NULL, test_pause_does_not_pollute_modifiers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_special_sequences_are_swallowed_fragment_by_fragment, NULL, test_special_sequences_are_swallowed_fragment_by_fragment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_e0_sequence_every_fragment_point, NULL, test_e0_sequence_every_fragment_point, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_truncated_prefix_expires_after_100ms, NULL, test_truncated_prefix_expires_after_100ms, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_late_byte_after_expired_prefix_starts_a_fresh_sequence, NULL, test_late_byte_after_expired_prefix_starts_a_fresh_sequence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unknown_code_has_no_character, NULL, test_unknown_code_has_no_character, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_keypad_slash_and_enter_are_supported, NULL, test_keypad_slash_and_enter_are_supported, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_navigation_and_numpad_report_physical_only, NULL, test_navigation_and_numpad_report_physical_only, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_numpad_digits_are_not_text, NULL, test_numpad_digits_are_not_text, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_down_caches_the_character, NULL, test_down_caches_the_character, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_corrupt_sequence_consumes_the_offending_byte, NULL, test_corrupt_sequence_consumes_the_offending_byte, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_feed_rejects_null_arguments, NULL, test_feed_rejects_null_arguments, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_null_state_is_silently_ignored_where_there_is_no_errno, NULL, test_null_state_is_silently_ignored_where_there_is_no_errno, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_init_applies_initial_modifiers, NULL, test_init_applies_initial_modifiers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_decoder_state_is_stack_allocatable, NULL, test_decoder_state_is_stack_allocatable, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_valid_nonces_are_accepted, NULL, test_valid_nonces_are_accepted, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_invalid_nonces_are_rejected, NULL, test_invalid_nonces_are_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_null_nonce_is_rejected, NULL, test_null_nonce_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_the_maximum_length_is_inclusive, NULL, test_the_maximum_length_is_inclusive, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_the_control_path_is_exactly_the_fixed_shape, NULL, test_the_control_path_is_exactly_the_fixed_shape, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_a_rejected_nonce_never_builds_a_path, NULL, test_a_rejected_nonce_never_builds_a_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_a_too_small_buffer_is_rejected, NULL, test_a_too_small_buffer_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_a_null_output_buffer_is_rejected, NULL, test_a_null_output_buffer_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_a_zero_length_output_buffer_is_rejected, NULL, test_a_zero_length_output_buffer_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_a_path_escape_cannot_be_built, NULL, test_a_path_escape_cannot_be_built, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_create_and_destroy, NULL, test_lifecycle_create_and_destroy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_rollback_each_stage, NULL, test_lifecycle_rollback_each_stage, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_mouse_degradation, NULL, test_lifecycle_mouse_degradation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_second_create_is_ebusy, NULL, test_lifecycle_second_create_is_ebusy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_synthetic_and_mode_rules, NULL, test_lifecycle_synthetic_and_mode_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lifecycle_failed_create_keeps_previous_owner, NULL, test_lifecycle_failed_create_keeps_previous_owner, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_caps_seeding_converts_kernel_caps_bit, NULL, test_caps_seeding_converts_kernel_caps_bit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_caps_seeding_drops_aggregate_modifier_bits, NULL, test_caps_seeding_drops_aggregate_modifier_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_caps_seeding_absent_caps_stays_lowercase, NULL, test_caps_seeding_absent_caps_stays_lowercase, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_read_errors, NULL, test_pump_read_errors, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_short_read_carries_prefix, NULL, test_pump_short_read_carries_prefix, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_poll_flags_map_to_errors, NULL, test_pump_poll_flags_map_to_errors, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_budgets_and_fifo_capacity, NULL, test_pump_budgets_and_fifo_capacity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_down_up_not_merged, NULL, test_pump_down_up_not_merged, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_queued_snapshot_travels_with_event, NULL, test_pump_queued_snapshot_travels_with_event, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pump_queued_ctrl_cancels_current_key, NULL, test_pump_queued_ctrl_cancels_current_key, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lvgl_release_identity_is_guarded, NULL, test_lvgl_release_identity_is_guarded, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_platform_callbacks_only_inside_step, NULL, test_platform_callbacks_only_inside_step, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_platform_lost_owner_stops_delivery, NULL, test_platform_lost_owner_stops_delivery, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_platform_input_error_enters_terminal_path, NULL, test_platform_input_error_enters_terminal_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_create_destroy_cycles_return_to_baseline, NULL, test_create_destroy_cycles_return_to_baseline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_gfx_input_wrappers_only_intercept_the_registered_handle, NULL, test_gfx_input_wrappers_only_intercept_the_registered_handle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_tab_cycles_and_skips_hidden_disabled, NULL, test_tab_cycles_and_skips_hidden_disabled, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_focus_outline_is_pixel_observable, NULL, test_focus_outline_is_pixel_observable, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_repeat_400ms_then_40ms_and_deadline, NULL, test_repeat_400ms_then_40ms_and_deadline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_consumed_shortcut_and_space_policy, NULL, test_consumed_shortcut_and_space_policy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_editing_keys_in_textinput, NULL, test_editing_keys_in_textinput, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pointer_click_clamp_slider_and_buttons, NULL, test_pointer_click_clamp_slider_and_buttons, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_hover_wheel_scroll_and_focus_preservation, NULL, test_hover_wheel_scroll_and_focus_preservation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_cursor_icon_resource_and_rendering, NULL, test_cursor_icon_resource_and_rendering, NULL);


static void test_ps2_super_modifier_bits(void)
{
    gui_ps2_state_t st;
    gui_ps2_init(&st, 0u);
    gui_key_event_t ev[8];
    /* Left Super down: E0 5B, then 'd' (0x20), then 'd' up (0xA0), then Left Super up: E0 DB */
    const uint8_t seq1[] = { 0xE0, 0x5B, 0x20, 0xA0, 0xE0, 0xDB };
    size_t n = 0;
    for (size_t i = 0; i < sizeof(seq1); ++i) {
        gui_key_event_t one;
        if (gui_ps2_feed(&st, seq1[i], 100u + i, &one) == 1) {
            ev[n++] = one;
        }
    }
    assert_eq(n, 4u);
    assert_eq(ev[0].physical_key, GUI_PS2_KEY_LSUPER);
    assert_eq(ev[0].action, GUI_KEY_DOWN);
    assert_true((ev[0].modifiers & GUI_MOD_LSUPER) != 0);
    assert_eq(ev[1].physical_key, 0x20u);
    assert_eq(ev[1].action, GUI_KEY_DOWN);
    assert_true((ev[1].modifiers & GUI_MOD_LSUPER) != 0);
    assert_eq(ev[1].codepoint, 0u);
    assert_eq(ev[3].physical_key, GUI_PS2_KEY_LSUPER);
    assert_eq(ev[3].action, GUI_KEY_UP);
    assert_true((ev[3].modifiers & GUI_MOD_LSUPER) == 0);

    /* Right Super down/up: E0 5C / E0 DC */
    const uint8_t seq2[] = { 0xE0, 0x5C, 0xE0, 0xDC };
    n = 0;
    for (size_t i = 0; i < sizeof(seq2); ++i) {
        gui_key_event_t one;
        if (gui_ps2_feed(&st, seq2[i], 200u + i, &one) == 1) {
            ev[n++] = one;
        }
    }
    assert_eq(n, 2u);
    assert_eq(ev[0].physical_key, GUI_PS2_KEY_RSUPER);
    assert_true((ev[0].modifiers & GUI_MOD_RSUPER) != 0);
    assert_true((ev[1].modifiers & GUI_MOD_RSUPER) == 0);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_ps2_super_modifier_bits, NULL, test_ps2_super_modifier_bits, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
