#ifndef OS01_WM_INTERNAL_H
#define OS01_WM_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wm/wm.h>

#define WM_MAX_SURFACES        32u
#define WM_BUFFER_SLOTS        2u
#define WM_RX_BUF_CAP          16384u
#define WM_TX_BUF_CAP          16384u
#define WM_V2_TX_BUF_CAP       (128u * 1024u)
#define WM_HANDSHAKE_TIMEOUT_MS 5000
#define WM_SHM_CREATE_RETRIES  8u

typedef enum wm_transport_kind {
    WM_TRANSPORT_UNIX = 0u,
    WM_TRANSPORT_TCP  = 1u
} wm_transport_kind_t;

typedef struct wm_shm_slot {
    uint32_t *pixels;
    size_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t gen;
    bool busy;
    bool valid;
    bool is_inline;
    wm_rect_t pending_damage[WM_MAX_DAMAGE_RECTS];
    uint32_t pending_damage_count;
    bool full_damage_pending;
} wm_shm_slot_t;

struct wm_surface {
    wm_client_t *client;
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    uint32_t next_buffer_gen;
    uint32_t next_acquire_slot;
    wm_shm_slot_t slots[WM_BUFFER_SLOTS];
    bool alive;
    bool fixed_size;
};

struct wm_client {
    int fd;
    wm_transport_kind_t transport;
    bool connected;
    bool disconnect_notified;
    wm_callbacks_t callbacks;
    void *user_data;
    wm_screen_info_t screen;

    uint32_t next_surface_id;
    uint32_t next_ping_serial;
    uint32_t last_pong_serial;
    uint32_t next_clipboard_serial;

    wm_surface_t *surfaces[WM_MAX_SURFACES];

    uint8_t rx_buf[WM_RX_BUF_CAP];
    size_t rx_len;

    uint8_t tx_buf[WM_TX_BUF_CAP];
    uint8_t *tx_dyn_buf;
    size_t tx_cap;
    size_t tx_off;
    size_t tx_len;

    uint8_t *v2_tile_raw;
    uint8_t *v2_tile_pkt;
};

/* Internal helpers shared between wm_client.c and wm_surface.c */
int wm_client_send_msg(wm_client_t *client,
                       uint16_t type,
                       uint32_t object_id,
                       const void *payload,
                       uint32_t payload_len);
int wm_client_send_msg_v2(wm_client_t *client,
                          uint16_t type,
                          uint32_t object_id,
                          const void *payload,
                          uint32_t payload_len);
int wm_client_send_msg_fd(wm_client_t *client,
                          uint16_t type,
                          uint32_t object_id,
                          const void *payload,
                          uint32_t payload_len,
                          int fd);
void wm_client_mark_disconnected(wm_client_t *client, int err);
int wm_client_register_surface(wm_client_t *client, wm_surface_t *surface);
void wm_client_unregister_surface(wm_client_t *client, wm_surface_t *surface);
wm_surface_t *wm_client_find_surface(wm_client_t *client, uint32_t surface_id);

void wm_surface_handle_buffer_release(wm_surface_t *surface,
                                      uint32_t buffer_id,
                                      uint32_t buffer_gen);
void wm_surface_unmap_all_slots(wm_surface_t *surface);

#endif /* OS01_WM_INTERNAL_H */
