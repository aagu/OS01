#ifndef _GUI_RESOURCE_H
#define _GUI_RESOURCE_H

/*
 * gui_resource.h — 字体与图标资源公共接口（GUI-4）
 *
 * 本头定义外部 .gfont A8 位图字体的按需加载接口与内嵌 16x16 A8 图标枚举。
 * 内嵌 5 档 ASCII A8 字体随库内置，无需文件系统即可工作；中文等大字符集
 * 可打包为 .gfont 文件，通过 gui_font_load_file() + gui_font_set_fallback()
 * 按需加载并缓存。
 */

#include <stddef.h>
#include <stdint.h>

#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 不透明外部字体句柄（由 .gfont 文件按需加载） */
typedef struct gui_font gui_font_t;

/* 默认按需字形缓存容量：128 KiB */
#define GUI_FONT_DEFAULT_CACHE_BYTES (128u * 1024u)

/**
 * @brief 从文件系统打开 .gfont 位图字体文件并建立 LRU 字形缓存
 *
 * 仅将文件头与紧凑字形索引表常驻内存，A8 字形位图在首次绘制该码点时
 * 通过 lseek() + read() 按需读入缓存。
 *
 * @param path        .gfont 文件路径（不可为 NULL）
 * @param cache_bytes 字形位图 LRU 缓存上限字节数（0 使用默认 128 KiB，最小 4 KiB）
 * @return 成功返回字体句柄；失败返回 NULL 并设置 errno（EINVAL/ENOENT/ENOMEM/EIO）
 */
gui_font_t *gui_font_load_file(const char *path, size_t cache_bytes);

/**
 * @brief 卸载外部字体并释放索引表、缓存与文件描述符
 *
 * 调用方必须先通过 gui_font_set_fallback(..., NULL) 或销毁平台解除绑定。
 * font == NULL 返回 -1（errno = EINVAL）。
 * 若该字体仍被任何存活平台引用，返回 -1（errno = EBUSY）且不释放。
 *
 * @param font 外部字体句柄
 * @return 0 成功；-1 失败（errno：EINVAL / EBUSY）
 */
int gui_font_unload(gui_font_t *font);

/**
 * @brief 为指定主题字号角色绑定（或清除）外部回退字体（如中文字体）
 *
 * 当内嵌 ASCII 字体中不存在目标码点时，渲染器自动查询该角色的回退字体。
 * font == NULL 表示清除该角色的回退字体。
 * 同一 gui_font_t 可绑定至多个 (platform, role) 槽位，每个槽位独立持有
 * 1 次引用计数；对同一 (platform, role) 重复绑定同一 font 为幂等操作。
 * 平台销毁时自动解除对所有已绑定外部字体的引用，但不自动卸载外部字体。
 *
 * @param platform 平台上下文句柄
 * @param role     主题字号角色
 * @param font     外部字体句柄（NULL 表示清除）
 * @return 0 成功；-1 失败（errno：EINVAL）
 */
int gui_font_set_fallback(gui_platform_t *platform, gui_theme_font_t role,
                          gui_font_t *font);

/**
 * @brief 内嵌 16x16 A8 图标枚举
 */
typedef enum {
    GUI_ICON_NONE = 0,
    GUI_ICON_FOLDER,
    GUI_ICON_TERMINAL,
    GUI_ICON_SYSTEM,
    GUI_ICON_SETTINGS,
    GUI_ICON_BACK,
    GUI_ICON_CLOSE,
    GUI_ICON_CHECK,
    GUI_ICON_COUNT /* 非法哨兵 */
} gui_icon_id_t;

/**
 * @brief 给按钮或标签设置内嵌图标（GUI_ICON_NONE 表示清除）
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄（BUTTON 或 LABEL）
 * @param icon     图标枚举值
 * @return 0 成功；-1 失败（errno：EINVAL 参数/枚举非法，EOPNOTSUPP 控件种类不支持）
 */
int gui_widget_set_icon(gui_platform_t *platform, gui_widget_t widget,
                        gui_icon_id_t icon);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_RESOURCE_H */
