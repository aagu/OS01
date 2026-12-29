#ifndef OS01_WM_SERVER_H
#define OS01_WM_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wm/wm_proto.h>
#include <wm/wm_proto_server_gen.h>
#include "wm_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WM_MAX_CLIENTS             16u
#define WM_CLIENT_RX_CAP           8192u
#define WM_CLIENT_V2_RX_CAP        (72u * 1024u)
#define WM_CLIENT_TX_CAP           16384u
#define WM_CLIENT_MAX_INLINE_BYTES (64u * 1024u * 1024u)
#define WM_PENDING_RELEASE_CAP     16u
#define WM_WIN_DAMAGE_CAP          64u
#define WM_SERVER_MAX_RX_FDS       16u

typedef struct wm_shm_slot {
    bool     mapped;
    bool     is_inline;
    uint32_t buffer_gen;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint32_t byte_size;
    uint32_t buffer_scale_pct;
    void    *addr;
} wm_shm_slot_t;

typedef struct wm_win_shm_state {
    wm_shm_slot_t           slots[2];
    wm_shm_slot_t           pending_slots[2];
    bool                    has_active;
    uint32_t                active_slot;
    uint32_t                active_gen;
    uint32_t                pending_buffer_scale_pct;
    wm_evt_buffer_release_t pending_release[WM_PENDING_RELEASE_CAP];
    size_t                  pending_release_count;
    wm_irect_t              pending_damage[WM_WIN_DAMAGE_CAP];
    size_t                  pending_damage_count;
} wm_win_shm_state_t;

typedef struct wm_rx_fd {
    int    fd;
    size_t rx_offset;
} wm_rx_fd_t;

typedef struct wm_client_conn {
    bool                   in_use;
    bool                   is_tcp;
    bool                   is_privileged_shell;
    bool                   greeted;
    bool                   drop_requested;
    bool                   kq_registered;
    bool                   kq_write_armed;
    int                    fd;
    uint32_t               peer_pid;
    uint32_t               capabilities;
    wm_proto_channel_ctx_t chan;
    uint8_t                rx_buf[WM_CLIENT_RX_CAP];
    uint8_t               *v2_rx_buf;
    size_t                 v2_rx_cap;
    uint8_t               *rx_ptr;
    size_t                 rx_cap;
    size_t                 rx_len;
    uint64_t               inline_bytes_total;
    wm_rx_fd_t             rx_fds[WM_SERVER_MAX_RX_FDS];
    size_t                 rx_fd_count;
    uint8_t                tx_buf[WM_CLIENT_TX_CAP];
    size_t                 tx_len;
} wm_client_conn_t;

typedef struct wm_server {
    int                listen_fd;
    char               sock_path[128];
    int                tcp_listen_fd;
    uint16_t           tcp_listen_port;
    char               tcp_bind_addr[64];
    wm_scene_t         scene;
    wm_client_conn_t   clients[WM_MAX_CLIENTS];
    wm_win_shm_state_t win_shm[WM_MAX_WINDOWS];
    uint8_t            clipboard_data[WM_CLIPBOARD_MAX_BYTES];
    uint32_t           clipboard_len;
    uint32_t           clipboard_mime;
    uint32_t           clipboard_gen;
    uint32_t           shell_client_idx;
    uint32_t           shell_list_gen;
    bool               shell_list_dirty;
    uint32_t           theme_generation;
} wm_server_t;

void wm_server_init(wm_server_t *srv, int32_t screen_w, int32_t screen_h);
void wm_server_init_scaled(wm_server_t *srv, int32_t phys_w, int32_t phys_h,
                           uint32_t scale_pct);
bool wm_server_set_scale(wm_server_t *srv, uint32_t new_scale_pct);
int wm_server_listen(wm_server_t *srv, const char *sock_path);
int wm_server_listen_tcp(wm_server_t *srv, const char *host_port);
void wm_server_shutdown(wm_server_t *srv);

/* Accept all pending connections from listen_fd / tcp_listen_fd (non-blocking). */
void wm_server_accept_pending(wm_server_t *srv);
void wm_server_accept_tcp_pending(wm_server_t *srv);

/* Attach a pre-connected privileged AF_UNIX SOCK_STREAM fd for the trusted Shell.
 * Takes ownership of fd on success; caller retains fd on failure. */
bool wm_server_fd_is_stream_socket(int fd);
int wm_server_attach_privileged_fd(wm_server_t *srv, int fd);

/* Flush coalesced WM_EVT_SHELL_WINDOW_LIST snapshot to the privileged Shell. */
void wm_server_flush_shell_events(wm_server_t *srv);

/* Read and process incoming frames from client[idx]. */
void wm_server_handle_client_read(wm_server_t *srv, uint32_t client_idx);

/* Flush pending non-blocking TX bytes for client[idx]. */
void wm_server_flush_client(wm_server_t *srv, uint32_t client_idx);

/* Flush all active clients' TX queues. */
void wm_server_flush_all(wm_server_t *srv);

/* Atomically drop client[idx], reclaiming all windows, shm, grabs, focus, and damage. */
void wm_server_drop_client(wm_server_t *srv, uint32_t client_idx);

/*
 * Unconditionally drain pending WM_EVT_BUFFER_RELEASE entries for all windows
 * and enqueue them into client TX buffers. Call once per event loop tick.
 */
void wm_server_drain_releases(wm_server_t *srv);

/* Access active committed front-buffer slot for rendering (or NULL if none). */
const wm_shm_slot_t *wm_server_get_active_slot(const wm_server_t *srv,
                                                wm_win_handle_t h);

/* Count currently connected clients / mapped windows (for probes & tests). */
uint32_t wm_server_client_count(const wm_server_t *srv);
uint32_t wm_server_mapped_window_count(const wm_server_t *srv);

/* Find the topmost mapped passive BACKGROUND window and return its client
 * peer PID (0 when unknown). Returns false when no such window exists. */
bool wm_server_mapped_passive_background(const wm_server_t *srv, uint32_t *out_pid);

/* Control-node helpers (OSREF-2 ③). */
int  wm_server_control_resize(wm_server_t *srv, uint32_t width, uint32_t height);
void wm_server_replace_clipboard(wm_server_t *srv, const uint8_t *data,
                                 uint32_t len, uint32_t source);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_SERVER_H */
