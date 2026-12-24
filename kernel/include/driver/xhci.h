/* kernel/include/driver/xhci.h — xHCI Host Controller Driver definitions */
#ifndef _DRIVER_XHCI_H
#define _DRIVER_XHCI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <driver/xhci_dma.h>
#include <driver/xhci_hid.h>
#include <sync/mutex.h>
#include <sync/wait.h>
#include <arch/spinlock.h>

/* Ring and TRB constants */
#define XHCI_TRB_RING_SIZE          256
#define XHCI_ERDP_EHB               (1ULL << 3)
#define XHCI_TRB_TYPE_NORMAL        1
#define XHCI_TRB_TYPE_SETUP_STAGE   2
#define XHCI_TRB_TYPE_DATA_STAGE    3
#define XHCI_TRB_TYPE_STATUS_STAGE  4
#define XHCI_TRB_TYPE_LINK          6
#define XHCI_TRB_TYPE_ENABLE_SLOT   9
#define XHCI_TRB_TYPE_DISABLE_SLOT  10
#define XHCI_TRB_TYPE_ADDRESS_DEV   11
#define XHCI_TRB_TYPE_CONFIG_EP     12
#define XHCI_TRB_TYPE_EVAL_CTX      13
#define XHCI_TRB_TYPE_RESET_EP      14
#define XHCI_TRB_TYPE_STOP_EP       15
#define XHCI_TRB_TYPE_SET_TR_DEQ    16
#define XHCI_TRB_TYPE_TRANSFER_EVT   32
#define XHCI_TRB_TYPE_CMD_CMPL_EVT   33
#define XHCI_TRB_TYPE_PORT_STATUS_EVT 34
#define XHCI_TRB_LINK_TC            (1U << 1)
#define XHCI_TRB_CYCLE_BIT          (1U << 0)

/* TRB Control field bits */
#define XHCI_TRB_C_ISP              (1U << 2)  /* Interrupt on Short Packet */
#define XHCI_TRB_C_IOC              (1U << 5)  /* Interrupt on Completion */
#define XHCI_TRB_C_IDT              (1U << 6)  /* Immediate Data Transfer */
#define XHCI_TRB_C_DIR              (1U << 16) /* Direction: 1 = IN */

/* Completion codes (TRB status bits [31:24]) */
#define XHCI_COMP_INVALID           0
#define XHCI_COMP_SUCCESS           1
#define XHCI_COMP_DATA_BUFFER       2
#define XHCI_COMP_BABBLE            3
#define XHCI_COMP_TX_ERR            4
#define XHCI_COMP_TRB_ERR           5
#define XHCI_COMP_STALL             6
#define XHCI_COMP_SHORT_TX          13
#define XHCI_COMP_NO_SLOTS          9
#define XHCI_COMP_SLOT_NOT_ENABLED  11
#define XHCI_COMP_CONTEXT_STATE_ERR 19
#define XHCI_COMP_STOPPED           26
#define XHCI_COMP_STOPPED_LENGTH_INVALID 27
#define XHCI_COMP_STOPPED_SHORT_PACKET   28

/* PORTSC (Port Status and Control) bits */
#define XHCI_PORTSC_CCS             (1U << 0)   /* Current Connect Status (RO) */
#define XHCI_PORTSC_PED             (1U << 1)   /* Port Enabled/Disabled (RW1C) */
#define XHCI_PORTSC_OCA             (1U << 3)   /* Over-current Active (RO) */
#define XHCI_PORTSC_PR              (1U << 4)   /* Port Reset (RW) */
#define XHCI_PORTSC_PLS_MASK        (0xFU << 5) /* Port Link State */
#define XHCI_PORTSC_PP              (1U << 9)   /* Port Power (RW) */
#define XHCI_PORTSC_SPEED_MASK      (0xFU << 10)/* Port Speed (RO) */
#define XHCI_PORTSC_CSC             (1U << 17)  /* Connect Status Change (RW1C) */
#define XHCI_PORTSC_PEC             (1U << 18)  /* Port Enable/Disable Change (RW1C) */
#define XHCI_PORTSC_WRC             (1U << 19)  /* Warm Port Reset Change (RW1C) */
#define XHCI_PORTSC_OCC             (1U << 20)  /* Over-current Change (RW1C) */
#define XHCI_PORTSC_PRC             (1U << 21)  /* Port Reset Change (RW1C) */
#define XHCI_PORTSC_PLC             (1U << 22)  /* Port Link State Change (RW1C) */
#define XHCI_PORTSC_CEC             (1U << 23)  /* Config Error Change (RW1C) */
#define XHCI_PORTSC_WPR             (1U << 31)  /* Warm Port Reset (RW) */

/* Writing these bits as 1 clears them; writing 0 leaves them unchanged.
 * Control-bit writes must preserve them: (portsc & ~XHCI_PORTSC_RW1C_MASK). */
#define XHCI_PORTSC_RW1C_MASK       (XHCI_PORTSC_PED | XHCI_PORTSC_CSC | \
                                     XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | \
                                     XHCI_PORTSC_OCC | XHCI_PORTSC_PRC | \
                                     XHCI_PORTSC_PLC | XHCI_PORTSC_CEC)

/* Port speed encodings (PORTSC bits [13:10]) */
#define XHCI_PORT_SPEED_FULL        1
#define XHCI_PORT_SPEED_LOW         2
#define XHCI_PORT_SPEED_HIGH        3
#define XHCI_PORT_SPEED_SUPER       4

/* Port Link State (PORTSC bits [8:5]) */
#define XHCI_PLS_U0                 0
#define XHCI_PLS_DISABLED           4
#define XHCI_PLS_RXDETECT           5
#define XHCI_PLS_INACTIVE           6
#define XHCI_PLS_POLLING            7
#define XHCI_PLS_RECOVERY           8
#define XHCI_PLS_HOT_RESET          9
#define XHCI_PLS_COMPLIANCE         10
#define XHCI_PLS_RESUME             15

/* xHCI Extended Capabilities */
#define XHCI_EXT_CAP_LEGACY         1
#define XHCI_EXT_CAP_PROTOCOL       2
#define XHCI_LEGSUP_BIOS_OWNED      (1U << 16)
#define XHCI_LEGSUP_OS_OWNED        (1U << 24)
#define XHCI_LEGCTL_SMI_ENABLES     ((1U << 0) | (1U << 1) | (1U << 4) | \
                                     (1U << 13) | (1U << 14) | (1U << 15))
#define XHCI_LEGCTL_RW1C            ((1U << 29) | (1U << 30) | (1U << 31))

/* Slots managed by the driver (1-based; array is sized [MAX + 1]) */
#define XHCI_MAX_MANAGED_SLOTS      32

/* USB descriptor types (bDescriptorType) */
#define USB_DESC_TYPE_DEVICE        1
#define USB_DESC_TYPE_CONFIGURATION 2
#define USB_DESC_TYPE_STRING        3
#define USB_DESC_TYPE_INTERFACE     4
#define USB_DESC_TYPE_ENDPOINT      5
#define USB_DESC_TYPE_HID           0x21
#define USB_DESC_TYPE_REPORT        0x22
#define USB_DESC_TYPE_SS_EP_COMPANION 0x30

/* xHCI endpoint types (Endpoint Context DW1 bits [5:3]) */
#define XHCI_EP_TYPE_INVALID        0
#define XHCI_EP_TYPE_ISOCH_OUT      1
#define XHCI_EP_TYPE_BULK_OUT       2
#define XHCI_EP_TYPE_INTR_OUT       3
#define XHCI_EP_TYPE_CONTROL        4
#define XHCI_EP_TYPE_ISOCH_IN       5
#define XHCI_EP_TYPE_BULK_IN        6
#define XHCI_EP_TYPE_INTR_IN        7

/* xHCI endpoint states (Output Endpoint Context DW0 bits [2:0]) */
#define XHCI_EP_STATE_DISABLED      0
#define XHCI_EP_STATE_RUNNING       1
#define XHCI_EP_STATE_HALTED        2
#define XHCI_EP_STATE_STOPPED       3
#define XHCI_EP_STATE_ERROR         4

/* Device Context Index bounds: EP0 is DCI 1, DCI 0 is the Slot Context */
#define XHCI_MIN_ENDPOINT_DCI       2
#define XHCI_MAX_ENDPOINT_DCI       31

/* Capability Register Offsets (relative to BAR0 MMIO base) */
#define XHCI_CAP_CAPLENGTH          0x00
#define XHCI_CAP_HCIVERSION         0x02
#define XHCI_CAP_HCSPARAMS1         0x04
#define XHCI_CAP_HCSPARAMS2         0x08
#define XHCI_CAP_HCSPARAMS3         0x0C
#define XHCI_CAP_HCCPARAMS1         0x10
#define XHCI_CAP_DBOFF              0x14
#define XHCI_CAP_RTSOFF             0x18

/* Operational Register Offsets (relative to op_regs = mmio_virt + cap_length) */
#define XHCI_OP_USBCMD              0x00
#define XHCI_OP_USBSTS              0x04
#define XHCI_OP_PAGESIZE            0x08
#define XHCI_OP_DNCTRL              0x14
#define XHCI_OP_CRCR                0x18
#define XHCI_OP_DCBAAP              0x30
#define XHCI_OP_CONFIG              0x38
#define XHCI_OP_PORTSC(port)        (0x400U + ((uint32_t)(port) - 1U) * 0x10U)

/* USBCMD bits */
#define XHCI_CMD_RS                 (1U << 0)
#define XHCI_CMD_HCRST              (1U << 1)
#define XHCI_CMD_INTE               (1U << 2)
#define XHCI_CMD_HSEE               (1U << 3)

/* USBSTS bits */
#define XHCI_STS_HCH                (1U << 0)
#define XHCI_STS_HSE                (1U << 2)
#define XHCI_STS_EINT               (1U << 3)
#define XHCI_STS_CNR                (1U << 11)

/* Runtime & Interrupter 0 Register Offsets (relative to rt_regs + 0x20) */
#define XHCI_INTR_IMAN              0x00
#define XHCI_INTR_IMOD              0x04
#define XHCI_INTR_ERSTSZ            0x08
#define XHCI_INTR_ERSTBA            0x10
#define XHCI_INTR_ERDP              0x18

/* IMAN bits */
#define XHCI_IMAN_IP                (1U << 0)
#define XHCI_IMAN_IE                (1U << 1)
#define XHCI_IMOD_DEFAULT           160U /* ~40 us moderation (250 ns units) */
#define XHCI_IRQ_SILENT_FALLBACK_THRESHOLD 2U

enum xhci_irq_mode {
    XHCI_IRQ_MODE_POLL = 0,
    XHCI_IRQ_MODE_INTX,
    XHCI_IRQ_MODE_MSI,
    XHCI_IRQ_MODE_MSIX,
    XHCI_IRQ_MODE_PLATFORM,
};

/* 16-byte Generic TRB (Transfer Request Block) */
struct xhci_trb {
    uint64_t parameter;
    uint32_t status;
    uint32_t control;
} __attribute__((packed));

/* Event Ring Segment Table Entry (16 bytes) */
struct xhci_erst_entry {
    uint64_t ring_segment_base_address;
    uint16_t ring_segment_size;
    uint16_t rsvdz;
    uint32_t rsvdz2;
} __attribute__((packed));

/* 18-byte Standard USB Device Descriptor (USB 2.0 §9.5) */
struct usb_device_descriptor {
    uint8_t  bLength;            /* 18 */
    uint8_t  bDescriptorType;    /* 1 = DEVICE */
    uint16_t bcdUSB;             /* USB Spec release (e.g. 0x0200, 0x0300) */
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;    /* Max packet size for EP0 */
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
} __attribute__((packed));

/* USB Standard Configuration Descriptor (USB 2.0 §9.5, 9 bytes) */
struct usb_config_descriptor {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  bMaxPower;
} __attribute__((packed));

/* USB Standard Interface Descriptor (USB 2.0 §9.4, 9 bytes) */
struct usb_interface_descriptor {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bInterfaceNumber;
    uint8_t  bAlternateSetting;
    uint8_t  bNumEndpoints;
    uint8_t  bInterfaceClass;
    uint8_t  bInterfaceSubClass;
    uint8_t  bInterfaceProtocol;
    uint8_t  iInterface;
} __attribute__((packed));

/* USB Standard Endpoint Descriptor (USB 2.0 §9.3.7, 7 bytes) */
struct usb_endpoint_descriptor {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;  /* bit 7: 1=IN, 0=OUT; bits 3:0: EP num */
    uint8_t  bmAttributes;      /* bits 1:0: 0=Ctrl, 1=Isoch, 2=Bulk, 3=Intr */
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
} __attribute__((packed));

/* USB HID Descriptor (USB 2.0 §9.23, 9 bytes) */
struct usb_hid_descriptor {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdHID;
    uint8_t  bCountryCode;
    uint8_t  bNumDescriptors;
    uint8_t  bReportDescriptorType;
    uint16_t wReportDescriptorLength;
} __attribute__((packed));

/* USB SuperSpeed Endpoint Companion Descriptor (USB 3.0 §9.6.7, 6 bytes) */
struct usb_ss_ep_companion_descriptor {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bMaxBurst;
    uint8_t  bmAttributes;
    uint16_t wBytesPerInterval;
} __attribute__((packed));

/* Per-endpoint transfer ring instance (dynamically allocated per DCI) */
struct xhci_ep_ring {
    struct xhci_dma_buf ring_dma;   /* 4KB DMA page for transfer ring */
    uint32_t enqueue;               /* Enqueue index (0..254) */
    uint8_t cycle;                  /* Producer cycle state */
    uint8_t dci;                    /* Device Context Index (2..31) */
    uint8_t ep_type;                /* XHCI_EP_TYPE_* */
    uint16_t max_packet_size;       /* Endpoint max packet size */
    uint8_t interval;               /* Computed xHCI interval exponent */
    uint8_t max_burst;              /* SuperSpeed Max Burst Size */
    uint16_t max_esit_payload;      /* SS periodic companion wBytesPerInterval */
    bool active;
    bool td_barred;                 /* Endpoint barred from new TDs until settled */
    bool recovery_half_done;        /* Reset/Stop + TT clear already completed */
    int recovery_rc;                /* Latest settled timeout/recovery status */

    /* Asynchronous Interrupt IN state (one in-flight TD / one result) */
    bool intr_bound;
    bool intr_retired;
    bool intr_pending;
    bool intr_result_valid;
    struct xhci_dma_buf intr_buf_dma;
    uint64_t intr_pending_trb_bus;
    struct xhci_intr_in_result intr_result;
};

/* Summary of the primary interface parsed from the descriptor hierarchy */
struct xhci_interface_info {
    uint8_t interface_num;
    uint8_t class_code;
    uint8_t subclass_code;
    uint8_t protocol;
    uint8_t num_endpoints;
    bool active;
};

/* Active USB Mass Storage (BOT) interface and its bulk endpoint pair */
struct xhci_msc_iface {
    bool active;
    uint8_t interface_num;
    uint8_t in_addr;
    uint8_t out_addr;
    uint8_t in_dci;
    uint8_t out_dci;
};

/* Context size helpers: HCCPARAMS1.CSZ selects 32B (csz=0) or 64B (csz=1)
 * context entries. Input context = [ctrl][slot][31 x ep]; device context =
 * [slot][31 x ep]. */
static inline void *xhci_input_ctrl_ctx(void *base, uint8_t csz)
{
    (void)csz;
    return base;
}

static inline void *xhci_input_slot_ctx(void *base, uint8_t csz)
{
    return (uint8_t *)base + (csz ? 64 : 32);
}

static inline void *xhci_input_ep0_ctx(void *base, uint8_t csz)
{
    return (uint8_t *)base + (csz ? 128 : 64);
}

static inline void *xhci_dev_slot_ctx(void *base, uint8_t csz)
{
    (void)csz;
    return base;
}

static inline void *xhci_dev_ep0_ctx(void *base, uint8_t csz)
{
    return (uint8_t *)base + (csz ? 64 : 32);
}

/* Input Context: [ctrl][slot][EP0 (DCI 1)][EP DCI 2..31] — the endpoint
 * context for a given DCI lives at index (1 + dci). */
static inline void *xhci_input_ep_ctx(void *base, uint8_t csz, uint8_t dci)
{
    return (uint8_t *)base + (1 + dci) * (csz ? 64 : 32);
}

/* Output Device Context: [slot][EP0 (DCI 1)][EP DCI 2..31] — the endpoint
 * context for a given DCI lives at index dci. */
static inline void *xhci_dev_ep_ctx(void *base, uint8_t csz, uint8_t dci)
{
    return (uint8_t *)base + dci * (csz ? 64 : 32);
}

/* Per-slot driver state (slot_id is 1-based) */
struct xhci_controller;
struct device;
struct xhci_location {
    uint32_t route;
    uint8_t root_port;
    uint8_t parent_slot;
    uint8_t parent_port;
    uint8_t depth;
    uint8_t speed_id;
    uint8_t speed_class;
    uint8_t tt_hub_slot;
    uint8_t tt_port;
};

enum xhci_tt_state {
    XHCI_TT_READY = 0,
    XHCI_TT_CLEARING,
    XHCI_TT_QUARANTINED
};

struct xhci_slot_alloc_result {
    uint8_t id;
    bool disable_confirmed;
    bool uncertain;
};

struct xhci_slot {
    struct xhci_controller *ctrl;
    uint8_t slot_id;
    uint8_t port_num;
    uint8_t speed;
    struct xhci_location loc;
    uint16_t max_packet_size;
    bool active;
    bool addr_completed;
    enum xhci_tt_state tt_state;
    bool is_hub;
    bool hub_ss;
    uint8_t hub_nports;
    uint8_t hub_ttt;
    uint16_t hub_port_probed_mask;

    /* DMA Allocations (each 4KB page) */
    struct xhci_dma_buf input_ctx_dma;
    struct xhci_dma_buf dev_ctx_dma;

    /* EP0 Transfer Ring (single 4KB page) */
    struct xhci_dma_buf ep0_ring_dma;
    uint32_t ep0_ring_enqueue;
    uint8_t ep0_ring_cycle;

    /* Dedicated 4KB DMA Data Buffer for Control Transfers */
    struct xhci_dma_buf data_dma;

    /* Lazy 64 KiB DMA staging window for Bulk Transfers */
    struct xhci_dma_buf bulk_staging_dma;

    bool ctx_published;
    bool disabled;
    bool poisoned;
    bool dma_retained;
    uint8_t pending_bulk_dci;
    uint64_t pending_bulk_trb_bus;

    /* Dynamically allocated endpoint ring table: array of pointers sized
     * (max_dci + 1).  Index 0 is unused, index 1 is EP0 (handled by the
     * dedicated EP0 ring), indexes 2..max_dci map to device endpoints. */
    struct xhci_ep_ring **ep_rings;
    uint8_t max_dci;

    /* Cached Device Descriptor */
    struct usb_device_descriptor desc;

    /* Cached Configuration Descriptor & parsed interface summary */
    struct usb_config_descriptor config_desc;
    struct xhci_interface_info iface;
    struct xhci_msc_iface msc_candidate;
    struct xhci_msc_iface msc_iface;
    struct xhci_hid_candidate hid_candidates[XHCI_HID_KINDS];
    uint8_t hub_status_dci;

    bool configured;

    /* Raw binary descriptors (Device Descriptor + Configuration Hierarchy) */
    uint8_t *raw_descriptors;
    uint16_t raw_descriptors_len;
};

#define XHCI_MAX_PROTO_CAPS 16

struct xhci_psi_entry {
    uint8_t valid;
    uint8_t speed_class;
    uint8_t psie;
    uint16_t psim;
    uint8_t plt;
};

struct xhci_proto_cap {
    uint8_t rev_major;
    uint8_t rev_minor;
    uint8_t port_off;
    uint8_t port_cnt;
    uint8_t psic;
    struct xhci_psi_entry psi[16];
};

struct xhci_boot_route {
    uint32_t profile_id;
    uint32_t route;
    uint8_t root_port;
    uint8_t depth;
};

/* Bounded per-controller Port Status Change (PSC) event queue */
#define XHCI_PSC_QUEUE_CAP      32U
#define XHCI_PSC_DEBOUNCE_NS    100000000ULL /* 100 ms USB attach/detach debounce */

struct xhci_psc_event {
    uint8_t port_id;
    uint64_t timestamp_ns;
};

struct xhci_psc_queue {
    spinlock_T lock;
    bool lock_init;
    struct xhci_psc_event items[XHCI_PSC_QUEUE_CAP];
    uint8_t head;
    uint8_t tail;
    uint8_t count;
    bool overflow_rescan;
};

/* xHCI Controller Instance State */
struct xhci_controller {
    struct pci_device *pdev;

    /* MMIO mappings */
    uint64_t mmio_phys;
    uint64_t mmio_len;
    volatile uint8_t *mmio_virt;
    volatile uint8_t *op_regs;   /* mmio_virt + cap_length */
    volatile uint8_t *rt_regs;   /* mmio_virt + rtsoff */
    volatile uint8_t *db_regs;   /* mmio_virt + dboff */

    /* Capability caches */
    uint32_t cap_length;
    uint32_t hci_version;
    uint32_t max_slots;
    uint32_t max_slots_en;
    uint32_t max_ports;
    uint32_t max_intrs;
    uint32_t max_scratchpads;
    uint32_t dboff;
    uint32_t rtsoff;
    uint8_t csz;                 /* context size: 0 = 32B, 1 = 64B */

    /* DMA Backend Ops (NULL = default coherent allocator) */
    const struct xhci_dma_ops *dma_ops;
    void *dma_ctx;

    /* DCBAA */
    struct xhci_dma_buf dcbaa_dma;

    /* Scratchpad Buffers */
    struct xhci_dma_buf scratchpad_array_dma;
    struct xhci_dma_buf *scratchpad_bufs;
    uint32_t scratchpad_count;

    /* Command Ring */
    struct xhci_dma_buf cmd_ring_dma;
    uint32_t cmd_ring_enqueue;
    uint8_t cmd_ring_cycle;

    /* Event Ring */
    struct xhci_dma_buf event_ring_dma;
    uint32_t event_ring_dequeue;
    uint8_t event_ring_cycle;

    /* ERST */
    struct xhci_dma_buf erst_dma;

    /* Managed device slots, indexed by 1-based slot_id */
    struct xhci_slot *slots[XHCI_MAX_MANAGED_SLOTS + 1];

    mutex_t io_lock;
    bool io_lock_init;
    struct xhci_psc_queue psc_queue;
    bool running;
    bool halted_confirmed;
    bool poisoned;
    bool dma_retained;
    bool default_addr_busy;
    bool default_addr_locked_out;
    uint8_t default_addr_root_port;
    bool ac64;
    bool ac64_valid;
    bool has_legsup;
    uint32_t legsup_offset;
    uint8_t port_proto[256];
    /* Canonical speed class (XHCI_PORT_SPEED_*) indexed by [proto_idx][psiv],
     * where proto_idx: 0 = USB2, 1 = USB3.  0 means unmapped. */
    uint8_t psi_speed_class[2][16];
    struct xhci_proto_cap proto_caps[XHCI_MAX_PROTO_CAPS];
    uint8_t num_proto_caps;
    uint8_t port_cap_idx[256];
    char loc_desc[32];
    struct xhci_boot_route boot_route;
    struct device *udm_parent;

    /* Interrupt-driven operation (USBHP-4) */
    enum xhci_irq_mode irq_mode;
    uint32_t irq_vector;
    bool irq_enabled;
    bool irq_pci_msi_allocated;
    bool irq_pci_msi_requested;
    bool irq_pci_intx_registered;
    void *irq_devres_handle;
    volatile uint64_t irq_count;
    volatile uint32_t irq_pending;
    uint32_t irq_silent_misses;
    uint32_t poll_fallback_count;
    wait_queue_t event_wq;
    bool event_wq_init;
};

static inline const char *xhci_ctrl_loc(const struct xhci_controller *ctrl)
{
    if (ctrl && ctrl->loc_desc[0] != '\0')
        return ctrl->loc_desc;
    return "bdf=00:00.0";
}

/* xHCI MMIO read/write accessors */
#ifndef xhci_read32
static inline uint32_t xhci_read32(volatile const void *addr)
{
    return *(volatile const uint32_t *)addr;
}
#endif

#ifndef xhci_write32
static inline void xhci_write32(volatile void *addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}
#endif

#ifndef xhci_read64
static inline uint64_t xhci_read64(volatile const void *addr)
{
    return *(volatile const uint64_t *)addr;
}
#endif

#ifndef xhci_write64
static inline void xhci_write64(volatile void *addr, uint64_t val)
{
    *(volatile uint64_t *)addr = val;
}
#endif

/* PCI Driver Callbacks & Public APIs */
int xhci_probe(struct pci_device *pdev, const struct pci_device_id *id);
void xhci_remove(struct pci_device *pdev);
int xhci_parse_capabilities(struct xhci_controller *ctrl);
int xhci_claim_legacy(struct xhci_controller *c);
int xhci_reset(struct xhci_controller *ctrl);
int xhci_alloc_dma(struct xhci_controller *ctrl);
void xhci_free_dma(struct xhci_controller *ctrl);
void xhci_setup_interrupter0(struct xhci_controller *ctrl);
int xhci_program_rings(struct xhci_controller *ctrl);
int xhci_run(struct xhci_controller *ctrl);
int xhci_stop(struct xhci_controller *ctrl);
int xhci_start(struct xhci_controller *ctrl);
int xhci_publish_controller(struct xhci_controller *ctrl);
void xhci_unpublish_controller(struct xhci_controller *ctrl);
int xhci_cmd_ring_enqueue(struct xhci_controller *ctrl, const struct xhci_trb *trb);
int xhci_poll_event_filtered(struct xhci_controller *ctrl, uint32_t target_type,
                             struct xhci_trb *out_evt, uint32_t timeout_loops);
int xhci_poll_cmd_completion(struct xhci_controller *ctrl, uint64_t expect_trb_phys,
                             struct xhci_trb *out_evt, uint32_t timeout_loops);
int xhci_poll_transfer(struct xhci_controller *ctrl, uint8_t slot_id,
                       struct xhci_trb *out_evt, uint32_t timeout_loops);
int xhci_port_reset(struct xhci_controller *ctrl, uint32_t port_num, uint8_t *out_speed);
int xhci_port_reset_force(struct xhci_controller *ctrl, uint32_t port_num, uint8_t *out_speed);
int xhci_enable_slot(struct xhci_controller *ctrl, uint8_t port_num, uint8_t speed,
                     uint8_t *out_slot_id);
int xhci_address_device(struct xhci_controller *ctrl, uint8_t slot_id);
void xhci_free_slot_locked(struct xhci_controller *ctrl, uint8_t slot_id);
void xhci_free_slot(struct xhci_controller *ctrl, uint8_t slot_id);
void xhci_reclaim_root_port_slots_locked(struct xhci_controller *ctrl,
                                          uint8_t root_port,
                                          uint8_t *out_reclaimed_slots,
                                          uint8_t *out_count,
                                          uint8_t cap);
bool xhci_slot_is_descendant_of(const struct xhci_controller *ctrl,
                                uint8_t slot_id, uint8_t ancestor_slot_id);
uint8_t xhci_find_child_slot_locked(const struct xhci_controller *ctrl,
                                    uint8_t parent_slot, uint8_t parent_port);
uint8_t xhci_collect_subtree_slots_locked(const struct xhci_controller *ctrl,
                                          uint8_t root_slot_id,
                                          uint8_t *out_slots, uint8_t cap);
uint8_t xhci_collect_root_port_slots_locked(const struct xhci_controller *ctrl,
                                            uint8_t root_port,
                                            uint8_t *out_slots, uint8_t cap);
void xhci_reclaim_subtree_locked(struct xhci_controller *ctrl,
                                 uint8_t root_slot_id,
                                 uint8_t *out_reclaimed_slots,
                                 uint8_t *out_count,
                                 uint8_t cap);

/* Port Status Change (PSC) TRB Port ID extraction (xHCI 6.4.2.3: DW0 bits 31:24) */
static inline uint8_t xhci_extract_psc_port_id(const struct xhci_trb *evt)
{
    return evt ? (uint8_t)((evt->parameter >> 24) & 0xFFU) : 0U;
}

void xhci_psc_queue_init(struct xhci_controller *ctrl);
void xhci_psc_enqueue(struct xhci_controller *ctrl, uint8_t port_id, uint64_t now_ns);
bool xhci_psc_dequeue_ready(struct xhci_controller *ctrl, uint64_t now_ns,
                            uint8_t *out_port_id, bool *out_overflow_rescan);
void xhci_free_endpoint_rings(struct xhci_slot *slot);
int xhci_ep0_ring_enqueue(struct xhci_slot *slot, const struct xhci_trb *trb);
int xhci_get_device_descriptor(struct xhci_controller *ctrl, uint8_t slot_id,
                               struct usb_device_descriptor *out_desc);
uint8_t xhci_calc_interval(uint8_t speed, uint8_t ep_type, uint8_t bInterval);
int xhci_parse_config_descriptor(struct xhci_slot *slot, const uint8_t *buffer,
                                  uint16_t length);
int xhci_setup_endpoint_rings(struct xhci_slot *slot, const uint8_t *buffer,
                               uint16_t length);
int xhci_get_config_descriptor(struct xhci_controller *ctrl, uint8_t slot_id,
                                struct usb_config_descriptor *out_desc);
int xhci_configure_endpoints(struct xhci_controller *ctrl, uint8_t slot_id);
int xhci_set_configuration(struct xhci_controller *ctrl, uint8_t slot_id,
                            uint8_t config_value);
struct xhci_setup {
    uint8_t type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;
};

enum xhci_cmd_state {
    XHCI_CMD_NOT_SUBMITTED = 0,
    XHCI_CMD_COMPLETED,
    XHCI_CMD_IN_FLIGHT_UNKNOWN
};

struct xhci_cmd_result {
    enum xhci_cmd_state state;
    struct xhci_trb event;
};

int xhci_control_in(struct xhci_controller *ctrl, uint8_t slot_id,
                    const struct xhci_setup *setup, void *dst,
                    size_t capacity, uint64_t deadline_ns);
int xhci_control_no_data_until(struct xhci_controller *ctrl, uint8_t slot_id,
                               const struct xhci_setup *setup, uint64_t deadline_ns);
int xhci_wait_min_ns(uint64_t duration_ns, uint64_t deadline_ns);
int xhci_submit_cmd_until_locked(struct xhci_controller *ctrl,
                                 const struct xhci_trb *trb,
                                 uint64_t deadline_ns,
                                 struct xhci_cmd_result *out_res);

struct xhci_hub_info;
struct xhci_enum_seed;

uint8_t xhci_speed_class(const struct xhci_controller *ctrl,
                         uint32_t port_num, uint8_t speed);
int xhci_child_location(const struct xhci_controller *ctrl, uint8_t parent_slot,
                        uint8_t port, uint8_t speed_class,
                        struct xhci_location *out_loc);
int xhci_enumerate_at(struct xhci_controller *ctrl, const struct xhci_location *loc,
                      const struct xhci_enum_seed *seed,
                      uint64_t deadline_ns, uint8_t *slot_id);
int xhci_configure_hub_slot(struct xhci_controller *ctrl, uint8_t slot_id,
                            const struct xhci_hub_info *info,
                            uint64_t deadline_ns);
int xhci_usb2_root_isolate(struct xhci_controller *ctrl, uint8_t port_num,
                           uint64_t cleanup_deadline_ns);
int xhci_parse_ext_caps(struct xhci_controller *ctrl, uint32_t hccparams1);

int xhci_tt_clear_locked(struct xhci_controller *ctrl, const struct xhci_location *loc,
                         uint8_t dev_addr, uint8_t ep_addr, uint8_t ep_type,
                         uint64_t cleanup_deadline_ns);
bool xhci_slot_transport_usable(const struct xhci_controller *ctrl, uint8_t slot_id);

#ifdef OS01_HOST_TEST
int xhci_msc_probe_controller(struct xhci_controller *ctrl, uint8_t *next_disk);
#endif

int xhci_control_no_data(struct xhci_controller *c, uint8_t slot, uint8_t type,
                         uint8_t req, uint16_t value, uint16_t index);
int xhci_bulk_transfer(struct xhci_controller *c, uint8_t slot, uint8_t dci,
                       void *cpu_buf, size_t len, size_t *actual);
int xhci_clear_halt(struct xhci_controller *c, uint8_t slot, uint8_t ep_addr);
int xhci_recover_bulk_timeout(struct xhci_controller *c, uint8_t slot, uint8_t dci);
void xhci_probe_ports(struct xhci_controller *ctrl);
void xhci_delay_ms(uint32_t ms);

uint8_t xhci_controller_count(void);
struct xhci_controller *xhci_controller_get(uint8_t index);

/* Asynchronous Interrupt IN lifecycle (caller holds ctrl->io_lock at runtime) */
int xhci_intr_in_prepare_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci);
int xhci_intr_in_submit_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci);
int xhci_intr_in_take_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci,
                             uint8_t *dst, size_t cap, struct xhci_intr_in_result *out);
void xhci_intr_in_retire_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci);
unsigned xhci_intr_in_pump_locked(struct xhci_controller *ctrl, unsigned budget);

/* Interrupt-driven API & hotplug wakeup stats (USBHP-4) */
const char *xhci_irq_mode_name(enum xhci_irq_mode mode);
int xhci_irq_enable(struct xhci_controller *ctrl);
void xhci_irq_disable(struct xhci_controller *ctrl);
bool xhci_irq_handle(struct xhci_controller *ctrl);
void xhci_irq_fallback_to_poll(struct xhci_controller *ctrl, const char *reason);
bool xhci_irq_note_silent_event(struct xhci_controller *ctrl);
bool xhci_psc_next_deadline_ns(struct xhci_controller *ctrl, uint64_t now_ns,
                               uint64_t *out_deadline_ns);
bool xhci_ctrl_has_active_hub(const struct xhci_controller *ctrl);
void xhci_hotplug_notify_irq(struct xhci_controller *ctrl);
struct xhci_hotplug_stats {
    uint64_t irq_wakes;
    uint64_t timer_wakes;
    uint64_t irq_events;
};
void xhci_hotplug_stats_get(struct xhci_hotplug_stats *out);
uint64_t xhci_hotplug_next_wait_ns(uint64_t now_ns);

extern const struct pci_driver xhci_pci_driver;

#endif /* _DRIVER_XHCI_H */
