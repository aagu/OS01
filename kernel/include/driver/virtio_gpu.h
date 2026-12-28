#ifndef OS01_DRIVER_VIRTIO_GPU_H
#define OS01_DRIVER_VIRTIO_GPU_H

#include <stdint.h>
#include <stddef.h>

/* Modern VirtIO-GPU PCI IDs (VirtIO 1.2 §4.1.2.1: 0x1040 + device_id 16) */
#define VIRTIO_PCI_VENDOR_ID           0x1AF4u
#define VIRTIO_PCI_DEVICE_ID_GPU       0x1050u

/* VirtIO-GPU feature bits */
#define VIRTIO_GPU_F_VIRGL             (1ULL << 0)
#define VIRTIO_GPU_F_EDID              (1ULL << 1)

/* VirtIO-GPU virtqueue indices */
#define VIRTIO_GPU_VQ_CONTROL          0u
#define VIRTIO_GPU_VQ_CURSOR           1u

/* Limits */
#define VIRTIO_GPU_MAX_SCANOUTS        16u
#define VIRTIO_GPU_DEFAULT_WIDTH       1024u
#define VIRTIO_GPU_DEFAULT_HEIGHT      768u
#define VIRTIO_GPU_MAX_WIDTH           3840u
#define VIRTIO_GPU_MAX_HEIGHT          2160u

/* Device configuration space offsets (struct virtio_gpu_config) */
#define VIRTIO_GPU_CFG_EVENTS_READ     0x00u
#define VIRTIO_GPU_CFG_EVENTS_CLEAR    0x04u
#define VIRTIO_GPU_CFG_NUM_SCANOUTS    0x08u
#define VIRTIO_GPU_CFG_NUM_CAPSETS     0x0Cu

/* Device config event bits */
#define VIRTIO_GPU_EVENT_DISPLAY       (1u << 0)

/* Control header flags */
#define VIRTIO_GPU_FLAG_FENCE          (1u << 0)

/* VirtIO-GPU 2D command types */
enum virtio_gpu_ctrl_type {
    /* 2D commands */
    VIRTIO_GPU_CMD_GET_DISPLAY_INFO        = 0x0100,
    VIRTIO_GPU_CMD_RESOURCE_CREATE_2D      = 0x0101,
    VIRTIO_GPU_CMD_RESOURCE_UNREF          = 0x0102,
    VIRTIO_GPU_CMD_SET_SCANOUT             = 0x0103,
    VIRTIO_GPU_CMD_RESOURCE_FLUSH          = 0x0104,
    VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D     = 0x0105,
    VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING = 0x0106,
    VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING = 0x0107,

    /* Cursor commands (submitted on cursorq) */
    VIRTIO_GPU_CMD_UPDATE_CURSOR           = 0x0300,
    VIRTIO_GPU_CMD_MOVE_CURSOR             = 0x0301,

    /* Success responses */
    VIRTIO_GPU_RESP_OK_NODATA              = 0x1100,
    VIRTIO_GPU_RESP_OK_DISPLAY_INFO        = 0x1101,

    /* Error responses */
    VIRTIO_GPU_RESP_ERR_UNSPEC             = 0x1200,
    VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY      = 0x1201,
    VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID = 0x1202,
    VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID= 0x1203,
    VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID = 0x1204,
    VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER  = 0x1205,
};

/* Pixel formats (OS01 FB_FORMAT_RGB32 little-endian 0x00RRGGBB == B8G8R8X8) */
enum virtio_gpu_formats {
    VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM = 1,
    VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM = 2,
    VIRTIO_GPU_FORMAT_A8R8G8B8_UNORM = 3,
    VIRTIO_GPU_FORMAT_X8R8G8B8_UNORM = 4,
    VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM = 67,
    VIRTIO_GPU_FORMAT_X8B8G8R8_UNORM = 68,
    VIRTIO_GPU_FORMAT_A8B8G8R8_UNORM = 121,
    VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM = 134,
};

struct __attribute__((packed)) virtio_gpu_ctrl_hdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint8_t  ring_idx;
    uint8_t  padding[3];
};

struct __attribute__((packed)) virtio_gpu_rect {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

struct __attribute__((packed)) virtio_gpu_display_one {
    struct virtio_gpu_rect r;
    uint32_t enabled;
    uint32_t flags;
};

struct __attribute__((packed)) virtio_gpu_resp_display_info {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_display_one pmodes[VIRTIO_GPU_MAX_SCANOUTS];
};

struct __attribute__((packed)) virtio_gpu_resource_create_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
};

struct __attribute__((packed)) virtio_gpu_resource_unref {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
};

struct __attribute__((packed)) virtio_gpu_mem_entry {
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
};

struct __attribute__((packed)) virtio_gpu_resource_attach_backing {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
};

struct __attribute__((packed)) virtio_gpu_set_scanout {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t scanout_id;
    uint32_t resource_id;
};

struct __attribute__((packed)) virtio_gpu_transfer_to_host_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
};

struct __attribute__((packed)) virtio_gpu_resource_flush {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t resource_id;
    uint32_t padding;
};


struct __attribute__((packed)) virtio_gpu_cursor_pos {
    uint32_t scanout_id;
    uint32_t x;
    uint32_t y;
    uint32_t padding;
};

struct __attribute__((packed)) virtio_gpu_update_cursor {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_cursor_pos pos;
    uint32_t resource_id;
    uint32_t hot_x;
    uint32_t hot_y;
    uint32_t padding;
};

/* Wire-format size assertions (VirtIO 1.2 §5.7.6) */
_Static_assert(sizeof(struct virtio_gpu_ctrl_hdr) == 24, "ctrl_hdr size");
_Static_assert(sizeof(struct virtio_gpu_rect) == 16, "rect size");
_Static_assert(sizeof(struct virtio_gpu_display_one) == 24, "display_one size");
_Static_assert(sizeof(struct virtio_gpu_resp_display_info) == 408, "display_info size");
_Static_assert(sizeof(struct virtio_gpu_resource_create_2d) == 40, "create_2d size");
_Static_assert(sizeof(struct virtio_gpu_resource_unref) == 32, "unref size");
_Static_assert(sizeof(struct virtio_gpu_mem_entry) == 16, "mem_entry size");
_Static_assert(sizeof(struct virtio_gpu_resource_attach_backing) == 32, "attach_backing size");
_Static_assert(sizeof(struct virtio_gpu_set_scanout) == 48, "set_scanout size");
_Static_assert(sizeof(struct virtio_gpu_transfer_to_host_2d) == 56, "transfer_2d size");
_Static_assert(sizeof(struct virtio_gpu_resource_flush) == 48, "flush size");
_Static_assert(sizeof(struct virtio_gpu_cursor_pos) == 16, "cursor_pos size");
_Static_assert(sizeof(struct virtio_gpu_update_cursor) == 56, "update_cursor size");

int virtio_gpu_pci_driver_init(void);

#endif /* OS01_DRIVER_VIRTIO_GPU_H */
