#!/usr/bin/env python3
"""
tools/gen_cjk_atlas.py — Build-time 500-Char CJK UI Font Subset Generator (GUI-6A)

Rasterizes 500 curated OS/UI Simplified Chinese characters at 16x16 4-bit alpha
(128 bytes/glyph) into libgfx/generated/gfx_cjk_font_data.h:
  - g_gfx_cjk_codepoints[500] : uint16_t sorted ascending (1,000 B)
  - g_gfx_cjk_metrics[500]    : uint32_t packed advance/offset/flags (2,000 B)
  - g_gfx_cjk_alpha4[64000]   : uint8_t flat 4-bit alpha nibbles (64,000 B)
  Total static .rodata = 67,000 bytes (< 128 KiB), zero pointer arrays (PIE-clean).

Usage:
    python3 tools/gen_cjk_atlas.py          # regenerate header
    python3 tools/gen_cjk_atlas.py --check  # verify committed header has no drift
"""

import argparse
import os
import sys
from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_HEADER = os.path.join(REPO_ROOT, "libgfx", "generated", "gfx_cjk_font_data.h")

FONT_CANDIDATES = [
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Regular.otf",
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
]

# Characters actually used by the gallery, widget labels and tests come first
# so the 500-glyph budget never drops visible UI text in favour of filler.
PRIORITY_CORPUS = (
    "组件终端文监控设置总览软包系统搜索图标或确认保存次要操作轮廓按钮本全部"
    "应用已启桌面主题概内核稳定充足网络服务正常储备挂载切换调色板撤销恢复默"
    "将配与缩放取消状态重"
)

# Curated 500-character OS01 UI Simplified Chinese corpus (system shell, apps,
# settings, networking, hardware, files, dialogs, dates, units, and gallery).
RAW_CORPUS = PRIORITY_CORPUS + (
    "的一是不了人我在有他这为之大来以个中上们到说国和地也子时道出而要于就下得可你年生"
    "自会那后能对着事其里所去行过家十用发天如然作方成者多日都三小军二无同么经法当起"
    "与好看学进种将还分此心前面又定见只主没公从系统设置终端文件管理软件包监视器编辑"
    "窗口面板应用桌面状态栏任务启动概览分屏关闭最小化最大还原全屏电源重启关机休眠锁"
    "无线网络有线以太连接断开密码验证地址端口路由代理主机名称域名搜索查找替换复制粘贴"
    "剪切撤销重做全选删除新建打开保存另存导出导入打印刷新加载进度完成失败成功警告错"
    "提示确认取消确定继续返回退出下一步上一步跳过忽略重试帮助关于版本更新检查安装卸"
    "升级清理缓存日志调试性能指标负载温度风扇频率核心线程进程内存硬盘磁盘分区挂载点"
    "目录路径权限用户组只读可写执行隐藏显示列表网格排序名称大小类型修改时间日期星期"
    "年月小时分钟秒今天昨天明天上午下午音量静音亮度对比度缩放比例分辨率刷新率配色主"
    "浅色深色自动跟随默认高对比度圆角阴影字体字号中文英文简体繁体语言区域键盘输入法"
    "鼠标触控板指针速度滚轮声音输出输入设备蓝牙外设驱动总线接口串口控制台命令行脚本"
    "运行停止暂停恢复开始结束测试通过未找到未知空无数据项目录表卡片按钮开关滑块标签"
    "导航栏侧边顶底弹窗对话框通知消息条徽章图标样式画廊组件演示示例交互预览模式切换"
    "鼠键焦点选中禁用启用悬停按下拖动滚动条边框轮廓填充背景前景表面容器变体主色辅色"
    "鼠鼠鼠鼠"
    "零一二三四五六七八九十百千万亿正负高低快慢长短宽高左右前后内外开关启停增减乘除"
    "协议内核空间驱动模块服务守护后台前台会话通道管道信号中断异常栈堆页表缓冲队列锁"
    "压缩解压校验哈希签名证书密钥加密解密安全沙箱策略规则允许拒绝限制配额统计报告总"
    "计平均峰值当前可用剩余已用总计容量带宽延迟丢包速率吞吐帧率毫秒微秒字节千兆太"
    "清屏历史命令参数选项帮助手册页退出码环境变量工作路径标准输出输入错误重定向管道"
    "编辑器行号列号缩进空格制表换行编码格式只读修改未保存放弃覆盖冲突合并差异提交分"
    "支标签拉取推送克隆仓库补丁构建编译链接目标架构平台工具链调试符号发布版本库依赖"
    "青翠石板兰花陶土柔和简约流畅清晰现代轻盈原生高效稳定可靠纯粹极简精致优雅舒适"
    "欢迎使用操作指南快捷方式偏好常规外观网络存储隐私关于本机设备信息序列号固件引导"
    "菜单栏工具栏状态区内容区标题栏控制中心快速设置通知中心日历时钟天气计算器画板"
    "播放器图片查看器音频视频录制截图录屏剪贴板回收站收藏夹最近使用下载文档图片音乐"
    "共享同步备份恢复导入导出归档索引过滤分组折叠展开置顶固定取消固定重命名属性详情"
)


def build_charset_500():
    seen = set()
    chars = []
    for ch in RAW_CORPUS:
        cp = ord(ch)
        if 0x4E00 <= cp <= 0x9FFF and cp not in seen:
            seen.add(cp)
            chars.append(cp)
            if len(chars) == 500:
                break
    # Fail loudly instead of padding with arbitrary low-frequency codepoints.
    if len(chars) < 500:
        raise ValueError(f"RAW_CORPUS has only {len(chars)} unique CJK chars, need 500")
    chars.sort()
    assert len(chars) == 500
    return chars


def find_font(explicit=None):
    if explicit:
        if not os.path.exists(explicit):
            raise FileNotFoundError(f"CJK font not found: {explicit}")
        return explicit
    for path in FONT_CANDIDATES:
        if os.path.exists(path):
            return path
    raise FileNotFoundError(f"No CJK font found in {FONT_CANDIDATES}")


def rasterize_glyph_16x16_4bit(font, cp):
    ch = chr(cp)
    img = Image.new("L", (16, 16), 0)
    draw = ImageDraw.Draw(img)
    bbox = draw.textbbox((0, 0), ch, font=font)
    gw = bbox[2] - bbox[0]
    gh = bbox[3] - bbox[1]
    ox = (16 - gw) // 2 - bbox[0]
    oy = (16 - gh) // 2 - bbox[1]
    draw.text((ox, oy), ch, fill=255, font=font)

    pixels = list(img.getdata())
    assert len(pixels) == 256
    packed = bytearray(128)
    for i in range(128):
        p0 = (pixels[i * 2] + 8) // 17
        p1 = (pixels[i * 2 + 1] + 8) // 17
        if p0 > 15:
            p0 = 15
        if p1 > 15:
            p1 = 15
        packed[i] = (p0 << 4) | p1
    return packed


def generate_header(font_path=None):
    font_path = find_font(font_path)
    # index=2 selects SC (Simplified Chinese) in NotoSansCJK-Regular.ttc if available
    try:
        font = ImageFont.truetype(font_path, 14, index=2)
    except Exception:
        font = ImageFont.truetype(font_path, 14)

    codepoints = build_charset_500()
    alpha_bytes = bytearray()
    metrics = []
    for idx, cp in enumerate(codepoints):
        packed = rasterize_glyph_16x16_4bit(font, cp)
        alpha_bytes.extend(packed)
        # Pack: bits 0..7 = advance (16), bits 8..15 = width (16), bits 16..23 = height (16), bits 24..31 = 0
        metrics.append((16 | (16 << 8) | (16 << 16)))

    total_bytes = len(codepoints) * 2 + len(metrics) * 4 + len(alpha_bytes)
    assert total_bytes == 67000, f"Expected 67000 bytes, got {total_bytes}"

    lines = [
        "/* AUTO-GENERATED by tools/gen_cjk_atlas.py — DO NOT EDIT BY HAND.",
        f" * 500 Simplified Chinese UI glyphs (16x16 4-bit alpha) = {total_bytes} bytes (< 128 KiB).",
        " * Flat arrays only (zero pointer arrays, PIE-clean).",
        " */",
        "#ifndef _LIBGFX_GENERATED_CJK_FONT_DATA_H",
        "#define _LIBGFX_GENERATED_CJK_FONT_DATA_H",
        "",
        "#include <stdint.h>",
        "",
        "#define GFX_CJK_GLYPH_COUNT      500u",
        "#define GFX_CJK_GLYPH_W          16u",
        "#define GFX_CJK_GLYPH_H          16u",
        "#define GFX_CJK_GLYPH_BYTES      128u",
        f"#define GFX_CJK_ATLAS_TOTAL_BYTES {total_bytes}u",
        "",
        "static const uint16_t g_gfx_cjk_codepoints[GFX_CJK_GLYPH_COUNT] = {",
    ]
    for i in range(0, len(codepoints), 10):
        chunk = codepoints[i:i + 10]
        lines.append("    " + ", ".join(f"0x{cp:04X}u" for cp in chunk) + ",")
    lines.append("};")
    lines.append("")

    lines.append("static const uint32_t g_gfx_cjk_metrics[GFX_CJK_GLYPH_COUNT] = {")
    for i in range(0, len(metrics), 8):
        chunk = metrics[i:i + 8]
        lines.append("    " + ", ".join(f"0x{m:08X}u" for m in chunk) + ",")
    lines.append("};")
    lines.append("")

    lines.append("static const uint8_t g_gfx_cjk_alpha4[GFX_CJK_GLYPH_COUNT * GFX_CJK_GLYPH_BYTES] = {")
    for i in range(0, len(alpha_bytes), 16):
        chunk = alpha_bytes[i:i + 16]
        lines.append("    " + ", ".join(f"0x{b:02X}u" for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* _LIBGFX_GENERATED_CJK_FONT_DATA_H */")
    lines.append("")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="Check committed header matches generator")
    ap.add_argument("--font", default=None, help="Explicit CJK font path for reproducible output")
    args = ap.parse_args()

    content = generate_header(args.font)
    if args.check:
        if not os.path.exists(OUT_HEADER):
            print(f"ERROR: {OUT_HEADER} does not exist", file=sys.stderr)
            return 1
        with open(OUT_HEADER, "r", encoding="utf-8") as f:
            existing = f.read()
        if existing != content:
            print(f"ERROR: {OUT_HEADER} is out of date; run tools/gen_cjk_atlas.py", file=sys.stderr)
            return 1
        print("gen_cjk_atlas: OK (500 glyphs, 67000 bytes)")
        return 0

    os.makedirs(os.path.dirname(OUT_HEADER), exist_ok=True)
    with open(OUT_HEADER, "w", encoding="utf-8") as f:
        f.write(content)
    print(f"Generated {OUT_HEADER} (500 glyphs, 67000 bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
