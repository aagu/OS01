#ifndef MOCK_WM_MULTI_H
#define MOCK_WM_MULTI_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#define MOCK_WM_MAX_CONN 8
#define MOCK_WM_ORDER_MAX 64
#define MOCK_WM_TITLE_MAX 64
#define MOCK_WM_MULTI_STORAGE_BYTES 131072u

typedef struct mock_wm_multi_conn_snapshot {
    bool active;
    int conn_index;
    bool greeted;
    bool surface_created;
    uint32_t surface_id;
    uint32_t layer;
    uint32_t width;
    uint32_t height;
    uint32_t anchor;
    uint32_t exclusive_zone;
    uint32_t zone_edge;
    uint32_t keyboard_interactivity;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    uint32_t surface_flags;
    uint32_t input_rect_count;
    uint32_t last_input_rect_flags;
    uint32_t last_input_rect_x;
    uint32_t last_input_rect_y;
    uint32_t last_input_rect_w;
    uint32_t last_input_rect_h;
    char title[MOCK_WM_TITLE_MAX];
    uint32_t attach_count;
    uint32_t commit_count;
    uint32_t destroy_count;
    uint32_t destroy_error_count;
    uint32_t ping_count;
    uint32_t pong_count;
    uint32_t error_count;
    uint16_t last_error_req;
    uint32_t last_error_code;
    uint16_t order[MOCK_WM_ORDER_MAX];
    uint32_t order_count;
} mock_wm_multi_conn_snapshot_t;

typedef struct mock_wm_multi {
    unsigned char storage[MOCK_WM_MULTI_STORAGE_BYTES];
} mock_wm_multi_t;

int mock_wm_multi_start(mock_wm_multi_t *srv, uint32_t width, uint32_t height,
                        const char *tag);
void mock_wm_multi_stop(mock_wm_multi_t *srv);
const char *mock_wm_multi_socket(const mock_wm_multi_t *srv);

void mock_wm_multi_set_create_error(mock_wm_multi_t *srv, uint32_t wm_code);
void mock_wm_multi_set_attach_error(mock_wm_multi_t *srv, int attach_at,
                                    uint32_t wm_code);
void mock_wm_multi_set_destroy_error(mock_wm_multi_t *srv, uint32_t wm_code);
void mock_wm_multi_set_commit_error(mock_wm_multi_t *srv, uint32_t wm_code);
void mock_wm_multi_set_drop_pong(mock_wm_multi_t *srv, bool drop);
void mock_wm_multi_set_flood_events(mock_wm_multi_t *srv, bool flood);

int mock_wm_multi_snapshot(mock_wm_multi_t *srv,
                           mock_wm_multi_conn_snapshot_t *out, int cap);
int mock_wm_multi_active_count(mock_wm_multi_t *srv);
int mock_wm_multi_send_key(mock_wm_multi_t *srv, int conn_idx,
                           uint16_t physical_key, uint32_t codepoint);
int mock_wm_multi_send_pointer(mock_wm_multi_t *srv, int conn_idx,
                               int32_t x, int32_t y, uint8_t buttons,
                               uint8_t changed_buttons);
int mock_wm_multi_send_dismiss(mock_wm_multi_t *srv, int conn_idx,
                               uint32_t reason);

#endif /* MOCK_WM_MULTI_H */
