/* shared/include/os01/test_proto.h — OS01EV v2 structured test protocol
 *
 * Header-only, freestanding-compatible (kernel, UEFI, userland, hosttests).
 * Frame wire format (one line per event, LF terminated):
 *   @OS01EV v=2 seq=<uint64_dec> crc=<4_hex_lower> <json_payload>\n
 *
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, xorout 0x0000)
 * computed over the raw <json_payload> bytes (excluding the trailing '\n').
 */
#ifndef _OS01_TEST_PROTO_H
#define _OS01_TEST_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define OS01_TEST_PROTO_VERSION    2u
#define OS01_TEST_PROTO_MAGIC      "@OS01EV"
#define OS01_TEST_MAX_PAYLOAD      960u
#define OS01_TEST_MAX_FRAME_LEN    1024u

static inline uint16_t os01_test_crc16(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint16_t crc = (uint16_t)0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (unsigned b = 0; b < 8u; b++) {
            if ((crc & (uint16_t)0x8000u) != 0u) {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ (uint16_t)0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

struct os01_test_jbuf {
    char *buf;
    size_t cap;
    size_t len;
    int overflow;
};

static inline void os01_test_jbuf_init(struct os01_test_jbuf *jb, char *buf, size_t cap)
{
    jb->buf = buf;
    jb->cap = cap;
    jb->len = 0u;
    jb->overflow = 0;
    if (buf && cap > 0u) {
        buf[0] = '\0';
    }
}

static inline void os01_test_jbuf_putc(struct os01_test_jbuf *jb, char c)
{
    if (!jb || jb->overflow || !jb->buf || jb->len + 1u >= jb->cap) {
        if (jb)
            jb->overflow = 1;
        return;
    }
    jb->buf[jb->len++] = c;
    jb->buf[jb->len] = '\0';
}

static inline void os01_test_jbuf_puts(struct os01_test_jbuf *jb, const char *s)
{
    if (!s)
        return;
    while (*s != '\0') {
        os01_test_jbuf_putc(jb, *s++);
    }
}

static inline void os01_test_jbuf_put_u64(struct os01_test_jbuf *jb, uint64_t val)
{
    char tmp[24];
    size_t n = 0u;
    if (val == 0u) {
        os01_test_jbuf_putc(jb, '0');
        return;
    }
    while (val > 0u) {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    while (n > 0u) {
        os01_test_jbuf_putc(jb, tmp[--n]);
    }
}

static inline void os01_test_jbuf_put_hex16(struct os01_test_jbuf *jb, uint16_t val)
{
    static const char hex[] = "0123456789abcdef";
    os01_test_jbuf_putc(jb, hex[(val >> 12) & 0xFu]);
    os01_test_jbuf_putc(jb, hex[(val >> 8) & 0xFu]);
    os01_test_jbuf_putc(jb, hex[(val >> 4) & 0xFu]);
    os01_test_jbuf_putc(jb, hex[val & 0xFu]);
}

static inline void os01_test_jbuf_put_json_str(struct os01_test_jbuf *jb, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    os01_test_jbuf_putc(jb, '"');
    if (s) {
        while (*s != '\0') {
            unsigned char c = (unsigned char)*s++;
            if (c == '"') {
                os01_test_jbuf_puts(jb, "\\\"");
            } else if (c == '\\') {
                os01_test_jbuf_puts(jb, "\\\\");
            } else if (c == '\b') {
                os01_test_jbuf_puts(jb, "\\b");
            } else if (c == '\f') {
                os01_test_jbuf_puts(jb, "\\f");
            } else if (c == '\n') {
                os01_test_jbuf_puts(jb, "\\n");
            } else if (c == '\r') {
                os01_test_jbuf_puts(jb, "\\r");
            } else if (c == '\t') {
                os01_test_jbuf_puts(jb, "\\t");
            } else if (c < 0x20u) {
                os01_test_jbuf_puts(jb, "\\u00");
                os01_test_jbuf_putc(jb, hex[(c >> 4) & 0xFu]);
                os01_test_jbuf_putc(jb, hex[c & 0xFu]);
            } else {
                os01_test_jbuf_putc(jb, (char)c);
            }
        }
    }
    os01_test_jbuf_putc(jb, '"');
}

/* Format a complete OS01EV v2 frame into out[0..out_cap-1].
 * Returns formatted length (excluding NUL) on success, or negative on error:
 *   -1: invalid args or payload contains CR/LF
 *   -2: payload exceeds OS01_TEST_MAX_PAYLOAD
 *   -3: output buffer too small
 */
static inline int os01_test_frame_format(char *out, size_t out_cap,
                                         uint64_t seq,
                                         const char *json_payload,
                                         size_t payload_len)
{
    if (!out || out_cap == 0u || !json_payload || payload_len == 0u)
        return -1;
    if (payload_len > OS01_TEST_MAX_PAYLOAD)
        return -2;
    for (size_t i = 0; i < payload_len; i++) {
        if (json_payload[i] == '\n' || json_payload[i] == '\r')
            return -1;
    }

    uint16_t crc = os01_test_crc16(json_payload, payload_len);
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, out, out_cap);
    os01_test_jbuf_puts(&jb, OS01_TEST_PROTO_MAGIC " v=2 seq=");
    os01_test_jbuf_put_u64(&jb, seq);
    os01_test_jbuf_puts(&jb, " crc=");
    os01_test_jbuf_put_hex16(&jb, crc);
    os01_test_jbuf_putc(&jb, ' ');
    for (size_t i = 0; i < payload_len; i++) {
        os01_test_jbuf_putc(&jb, json_payload[i]);
    }
    os01_test_jbuf_putc(&jb, '\n');
    if (jb.overflow)
        return -3;
    return (int)jb.len;
}

#endif /* _OS01_TEST_PROTO_H */
