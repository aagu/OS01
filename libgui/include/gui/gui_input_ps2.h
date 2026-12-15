#ifndef _GUI_INPUT_PS2_H
#define _GUI_INPUT_PS2_H

#include <stdint.h>

#include <gui/gui_input.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ═══════════════════════════════════════════════════════════════
 *  纯用户态 PS/2 Set 1 键盘解码器（公开接口）
 *
 *  内核路由（kernel/driver/input_route.c）向 ACTIVE 消费者发布的是
 *  **原始 Set 1 字节**：路由保证整段序列发布（租约边界干净），
 *  但载荷仍是未解码的字节。本解码器因此是同一套 Set 1 状态机的
 *  **独立实现**——它自行重新组帧并翻译字节。
 *
 *  本文件刻意不复用内核私有头与内核对象：
 *  kernel/include/driver/input_ps2.h 是内核私有接口，不在用户态
 *  包含路径上；用户态必须独立实现相同的语义。
 *
 *  解码器是纯函数式的状态机：不做设备 IO、不加锁、不调用 LVGL，
 *  只把字节流翻译成原生按键事件。因此它可以被任何独立应用直接
 *  使用——包括不链接 LVGL、也不使用 libgui 平台层的图形程序。
 *
 *  本头是 **唯一的类型定义处**：libgui/internal/gui_input_ps2.h 只
 *  转发到这里，两处不重复维护同一份定义。
 * ═══════════════════════════════════════════════════════════════ */

/* E0 前缀键的物理身份：0x100 | Set 1 扫描码（如 0x11D = 右 Ctrl）。 */
#define GUI_PS2_KEY_E0 0x100u

/* 修饰键与锁存键的 Set 1 物理身份。 */
#define GUI_PS2_KEY_LSHIFT     0x02Au
#define GUI_PS2_KEY_RSHIFT     0x036u
#define GUI_PS2_KEY_LCTRL      0x01Du
#define GUI_PS2_KEY_RCTRL      0x11Du
#define GUI_PS2_KEY_LALT       0x038u
#define GUI_PS2_KEY_RALT       0x138u
#define GUI_PS2_KEY_CAPS       0x03Au
#define GUI_PS2_KEY_NUMLOCK    0x045u
#define GUI_PS2_KEY_SCROLLLOCK 0x046u
#define GUI_PS2_KEY_LSUPER     0x15Bu
#define GUI_PS2_KEY_RSUPER     0x15Cu

/**
 * @brief 判断物理键身份是否为纯修饰键或锁存键（Shift/Ctrl/Alt/Caps/Num/Scroll/Super）
 */
static inline int gui_ps2_is_modifier_key(uint32_t physical_key)
{
    switch (physical_key) {
    case GUI_PS2_KEY_LSHIFT:
    case GUI_PS2_KEY_RSHIFT:
    case GUI_PS2_KEY_LCTRL:
    case GUI_PS2_KEY_RCTRL:
    case GUI_PS2_KEY_LALT:
    case GUI_PS2_KEY_RALT:
    case GUI_PS2_KEY_CAPS:
    case GUI_PS2_KEY_NUMLOCK:
    case GUI_PS2_KEY_SCROLLLOCK:
    case GUI_PS2_KEY_LSUPER:
    case GUI_PS2_KEY_RSUPER:
        return 1;
    default:
        return 0;
    }
}

/**
 * @brief 将主键区 Set 1 物理键身份按 Shift / Caps 状态翻译为 US ASCII（0 = 无字符）
 *
 * 只有主键区（0x00..0x7F，且非 E0 前缀）产生字符；字母受 Shift XOR Caps
 * 影响，数字与标点只受 Shift 影响。零控件与库链接依赖。
 */
static inline uint32_t gui_ps2_scancode_to_ascii(uint32_t physical_key,
                                                 int shift, int caps)
{
    typedef struct {
        char    base;
        char    shifted;
        uint8_t alpha;
    } gui_ps2_ascii_t;

    static const gui_ps2_ascii_t ascii_map[0x80] = {
        [0x02] = { '1', '!', 0 },  [0x03] = { '2', '@', 0 },
        [0x04] = { '3', '#', 0 },  [0x05] = { '4', '$', 0 },
        [0x06] = { '5', '%', 0 },  [0x07] = { '6', '^', 0 },
        [0x08] = { '7', '&', 0 },  [0x09] = { '8', '*', 0 },
        [0x0A] = { '9', '(', 0 },  [0x0B] = { '0', ')', 0 },
        [0x0C] = { '-', '_', 0 },  [0x0D] = { '=', '+', 0 },
        [0x10] = { 'q', 'Q', 1 },  [0x11] = { 'w', 'W', 1 },
        [0x12] = { 'e', 'E', 1 },  [0x13] = { 'r', 'R', 1 },
        [0x14] = { 't', 'T', 1 },  [0x15] = { 'y', 'Y', 1 },
        [0x16] = { 'u', 'U', 1 },  [0x17] = { 'i', 'I', 1 },
        [0x18] = { 'o', 'O', 1 },  [0x19] = { 'p', 'P', 1 },
        [0x1A] = { '[', '{', 0 },  [0x1B] = { ']', '}', 0 },
        [0x1E] = { 'a', 'A', 1 },  [0x1F] = { 's', 'S', 1 },
        [0x20] = { 'd', 'D', 1 },  [0x21] = { 'f', 'F', 1 },
        [0x22] = { 'g', 'G', 1 },  [0x23] = { 'h', 'H', 1 },
        [0x24] = { 'j', 'J', 1 },  [0x25] = { 'k', 'K', 1 },
        [0x26] = { 'l', 'L', 1 },  [0x27] = { ';', ':', 0 },
        [0x28] = { '\'', '"', 0 }, [0x29] = { '`', '~', 0 },
        [0x2B] = { '\\', '|', 0 }, [0x2C] = { 'z', 'Z', 1 },
        [0x2D] = { 'x', 'X', 1 },  [0x2E] = { 'c', 'C', 1 },
        [0x2F] = { 'v', 'V', 1 },  [0x30] = { 'b', 'B', 1 },
        [0x31] = { 'n', 'N', 1 },  [0x32] = { 'm', 'M', 1 },
        [0x33] = { ',', '<', 0 },  [0x34] = { '.', '>', 0 },
        [0x35] = { '/', '?', 0 },  [0x39] = { ' ', ' ', 0 },
    };

    if (physical_key >= 0x80u)
        return 0;

    const gui_ps2_ascii_t *entry = &ascii_map[physical_key];
    if (entry->base == 0)
        return 0;

    if (entry->alpha)
        return (uint32_t)(((shift != 0) ^ (caps != 0)) ? entry->shifted : entry->base);

    return (uint32_t)(shift ? entry->shifted : entry->base);
}

/* 被跟踪的物理键槽位：128 个普通 Set 1 扫描码 + 128 个 E0 扫描码。
 * 扫描码的 break 位（0x80）在归一化时被去掉，因此每个槽位对应
 * 一个物理键身份。 */
#define GUI_PS2_KEY_SLOTS 256

/* 普通扫描码槽位与 E0 扫描码槽位的分界。 */
#define GUI_PS2_KEY_SLOT_E0_BASE 128u

/* 截断前缀的过期时间（毫秒）：超过后前缀被丢弃，下一个字节重新
 * 开始一个序列。 */
#define GUI_PS2_PREFIX_TIMEOUT_MS 100u

/**
 * @brief 解码器状态（可栈分配，调用方持有）
 *
 * 持有：待定前缀、按下位图、每个 DOWN 缓存的字符、当前修饰键状态。
 *
 * 布局是公开契约的一部分：应用可以按栈对象持有它。
 */
typedef struct {
    uint8_t  prefix;      /* 待定前缀字节：0 = 无，0xE0 / 0xE1 */
    uint8_t  phase;       /* 前缀内的解析阶段（内部枚举，见 input_ps2.c） */
    uint64_t prefix_ms;   /* 待定前缀的起始时刻（毫秒） */
    uint16_t modifiers;   /* 当前修饰键状态（gui_modifier_t 位组合） */
    uint8_t  pressed[GUI_PS2_KEY_SLOTS / 8]; /* 按下位图 */
    uint8_t  cached[GUI_PS2_KEY_SLOTS];       /* 每个 DOWN 缓存的字符（0 = 无字符） */
} gui_ps2_state_t;

/**
 * @brief 物理键身份对应的状态槽位下标
 *
 * @param physical_key 物理键身份（普通扫描码或 0x100 | 扫描码）
 * @return 状态数组下标（0..GUI_PS2_KEY_SLOTS-1）
 */
static inline unsigned gui_ps2_key_slot(uint16_t physical_key)
{
    if (physical_key & GUI_PS2_KEY_E0)
        return GUI_PS2_KEY_SLOT_E0_BASE + (unsigned)(physical_key & 0x7Fu);
    return (unsigned)(physical_key & 0x7Fu);
}

/**
 * @brief 初始化解码器状态
 *
 * @param st               解码器状态
 * @param initial_modifiers 初始修饰键快照，**使用公共 gui_modifier_t 位序**
 *                          （GUI_MOD_CAPS = 1 << 6），不是内核
 *                          INPUT_ROUTE_MOD_* 的瞬时位；调用方负责换算。
 *
 * 【调用方前置条件】initial_modifiers 只允许传 0 或 GUI_MOD_CAPS。
 *
 * 只允许植入 **Caps 锁存位**（GUI_MOD_CAPS）：内核租约在 bind 时把已经按住
 * 的**所有键**（普通键与修饰键）标记为隔离（kernel/driver/input_route.c），
 * 并吞掉它们的 release（消费者不会收到孤立的 UP），因此快照里聚合的
 * Shift/Ctrl/Alt 位描述的是消费者**从未看到**的按下边沿——据此认为修饰键
 * 按住了，就是相信了一个它没有观察到的状态。
 * 而且内核根本不把这些位交给用户态：租约 UAPI 只发布 Caps 位。Caps 锁存位
 * 不同：它是**状态**而不是边沿，消费者没有别的途径知道它，所以它必须被植入。
 *
 * 本函数**原样保存**该参数，不做任何过滤或纠正：越界的位是调用方的错误，
 * 由调用方负责（本版不新增主动过滤行为）。
 *
 * NULL 状态指针被静默忽略：本函数没有返回值通道（返回 void），
 * 无法像 gui_ps2_feed() 那样回报 errno。
 */
void gui_ps2_init(gui_ps2_state_t *st, uint16_t initial_modifiers);

/**
 * @brief 送入一个 Set 1 字节
 *
 * 只报告**真实硬件边沿**：重复 make（typematic）不产生新的 DOWN 边沿，
 * 软件重复策略（首次 400 ms、后续 40 ms）由 libgui 的 LVGL 适配层负责。
 *
 * E0 前缀可跨任意 read 分片：前缀状态保存在 gui_ps2_state_t 里，
 * 所以一次 read 的最后一个字节是 E0、而下一个 read 的第一个字节是
 * 扫描码时，两者仍然配对成同一个物理键。
 *
 * @param st     解码器状态
 * @param byte   Set 1 字节
 * @param now_ms 当前时刻（毫秒）
 * @param out    输出事件（仅当返回 1 时有效）
 * @return 1 = 产生了一个边沿事件；0 = 无事件；-1 = 参数错误（errno 已设置）
 */
int gui_ps2_feed(gui_ps2_state_t *st, uint8_t byte, uint64_t now_ms,
                 gui_key_event_t *out);

/**
 * @brief 清理超时的待定前缀
 *
 * 距前缀起始超过 GUI_PS2_PREFIX_TIMEOUT_MS 时丢弃该前缀：下一个
 * 字节重新开始一个序列，截断的前缀永远不会复活成幽灵修饰键。
 *
 * NULL 状态指针被静默忽略：本函数没有返回值通道（返回 void），
 * 无法像 gui_ps2_feed() 那样回报 errno。
 *
 * @param st     解码器状态
 * @param now_ms 当前时刻（毫秒）
 */
void gui_ps2_expire(gui_ps2_state_t *st, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_INPUT_PS2_H */
