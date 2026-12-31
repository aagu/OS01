#!/usr/bin/env python3
"""
tools/gen_font_assets.py — Deterministic OS01 Disk Font Asset Pipeline (FONT-1)

Usage:
    python3 tools/gen_font_assets.py --generate   # (re)build assets/fonts/*.ttf + manifest.sha256
    python3 tools/gen_font_assets.py --check      # pure-stdlib offline integrity & SHA-256 gate
"""

import argparse
import hashlib
import os
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS_DIR = os.path.join(REPO_ROOT, "assets", "fonts")
MANIFEST_PATH = os.path.join(FONTS_DIR, "manifest.sha256")

VALID_SFNT_MAGICS = (
    b"\x00\x01\x00\x00",  # TrueType
    b"OTTO",              # OpenType CFF
    b"true",              # Apple TrueType
    b"typ1",              # Type 1 SFNT
    b"ttcf",              # TrueType Collection
)

SIZE_LIMITS = {
    "sans.ttf": 1024 * 1024,        # 1 MiB
    "mono.ttf": 512 * 1024,         # 512 KiB
    "cjk.ttf": 2 * 1024 * 1024,     # 2 MiB
    "icons.ttf": 1024 * 1024,       # 1 MiB (full MaterialSymbolsOutlined-Regular.ttf)
    "LICENSE": 64 * 1024,           # 64 KiB
}

REQUIRED_FILES = ("sans.ttf", "mono.ttf", "cjk.ttf", "icons.ttf", "LICENSE")

SANS_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
]

MONO_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
]

CJK_CANDIDATES = [
    ("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2),
    ("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", 2),
    ("/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Regular.otf", -1),
]


ICONS_CANDIDATES = [
    "/usr/share/fonts/truetype/material-symbols/MaterialSymbolsOutlined[FILL,GRAD,opsz,wght].ttf",
    "/usr/share/fonts/material-symbols/MaterialSymbolsOutlined[FILL,GRAD,opsz,wght].ttf",
]

# Ordered 22-icon Material Symbols Outlined codepoints matching gfx_icon_id_t (ICON-1).
ICON_UNICODES = [
    0xEB8E,  # GFX_ICON_TERMINAL   (terminal)
    0xEAA2,  # GFX_ICON_MONITOR    (monitor_heart)
    0xE2C7,  # GFX_ICON_FILES      (folder)
    0xE1A1,  # GFX_ICON_PACKAGES   (inventory_2)
    0xE8B8,  # GFX_ICON_SETTINGS   (settings)
    0xE5C3,  # GFX_ICON_APPS       (apps)
    0xE53B,  # GFX_ICON_OVERVIEW   (layers)
    0xE949,  # GFX_ICON_SPLIT      (vertical_split)
    0xE63E,  # GFX_ICON_WIFI       (wifi)
    0xE899,  # GFX_ICON_SSH        (lock)
    0xE1E0,  # GFX_ICON_USB        (usb)
    0xE518,  # GFX_ICON_SUN        (light_mode)
    0xE51C,  # GFX_ICON_MOON       (dark_mode)
    0xE3AB,  # GFX_ICON_BRIGHTNESS (brightness_6)
    0xE050,  # GFX_ICON_VOLUME     (volume_up)
    0xEF7A,  # GFX_ICON_SEARCH     (search)
    0xE5CD,  # GFX_ICON_CLOSE      (close)
    0xE931,  # GFX_ICON_MINIMIZE   (minimize)
    0xE3C6,  # GFX_ICON_MAXIMIZE   (crop_square)
    0xE3E0,  # GFX_ICON_RESTORE    (filter_none)
    0xF8C7,  # GFX_ICON_POWER      (power_settings_new)
    0xF097,  # GFX_ICON_EDITOR     (edit)
    0xE5D2,  # GFX_ICON_MENU       (menu)
    0xE5C4,  # GFX_ICON_ARROW_BACK (arrow_back)
    0xE5D8,  # GFX_ICON_ARROW_UP   (arrow_upward)
    0xE5D4,  # GFX_ICON_MORE_VERT  (more_vert)
]

# Legacy GUI-6A/6D UI corpus — guaranteed 100% present in cjk.ttf.
OS01_CJK_UI_CORPUS = (
    "组件终端文监控设置总览软包系统搜索图标或确认保存次要操作轮廓按钮本全部"
    "应用已启桌面主题概内核稳定充足网络服务正常储备挂载切换调色板撤销恢复默"
    "将配与缩放取消状态重"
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


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def find_existing(candidates):
    for item in candidates:
        path = item[0] if isinstance(item, tuple) else item
        if os.path.isfile(path):
            return item
    raise FileNotFoundError(f"None of the upstream font candidates exist: {candidates}")


def build_sans_unicodes():
    cps = set()
    ranges = [
        (0x0020, 0x007E),  # Basic Latin
        (0x00A0, 0x024F),  # Latin-1 Supplement + Latin Extended-A/B
        (0x2000, 0x206F),  # General Punctuation
        (0x20A0, 0x20CF),  # Currency Symbols
        (0x2100, 0x214F),  # Letterlike Symbols
        (0x2190, 0x21FF),  # Arrows
        (0x2200, 0x22FF),  # Mathematical Operators
        (0x2500, 0x259F),  # Box Drawing + Block Elements
        (0x25A0, 0x25FF),  # Geometric Shapes
        (0x2600, 0x26FF),  # Miscellaneous Symbols
        (0x2700, 0x27BF),  # Dingbats
        (0xFFFD, 0xFFFD),  # Replacement Character
    ]
    for lo, hi in ranges:
        cps.update(range(lo, hi + 1))
    return sorted(cps)


def build_cjk_unicodes():
    cps = set()
    # 1. All OS01 UI corpus characters
    for ch in OS01_CJK_UI_CORPUS:
        cps.add(ord(ch))
    # 2. GB2312 Level-1 common Simplified Chinese (3,755 chars)
    for b1 in range(0xB0, 0xD8):
        for b2 in range(0xA1, 0xFF):
            if b1 == 0xD7 and b2 > 0xF9:
                continue
            try:
                ch = bytes([b1, b2]).decode("gb2312")
                if len(ch) == 1:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass
    # 3. CJK Symbols & Punctuation + Fullwidth ASCII/Punctuation + common marks
    for lo, hi in ((0x3000, 0x303F), (0xFF01, 0xFF60), (0xFFE0, 0xFFE6)):
        cps.update(range(lo, hi + 1))
    cps.update((0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x00B7, 0xFFFD))
    return sorted(cps)


def subset_font(src_path, dst_path, unicodes, font_number=-1):
    from fontTools.subset import Options, Subsetter
    from fontTools.ttLib import TTFont

    opts = Options()
    opts.recalc_timestamp = False
    opts.recalc_bounds = True
    opts.recalc_average_width = True
    opts.hinting = False
    opts.desubroutinize = False
    opts.layout_features = ["*"]
    opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    opts.notdef_glyph = True
    opts.notdef_outline = True
    opts.drop_tables += ["DSIG"]

    kwargs = {}
    if font_number >= 0:
        kwargs["fontNumber"] = font_number
    font = TTFont(src_path, **kwargs)
    subsetter = Subsetter(options=opts)
    subsetter.populate(unicodes=unicodes)
    subsetter.subset(font)

    # Pin head timestamps for deterministic output across regenerations.
    if "head" in font:
        font["head"].created = 3800000000
        font["head"].modified = 3800000000

    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    font.save(dst_path)
    font.close()



def instantiate_and_subset_icons(src_path, dst_path, unicodes):
    from fontTools.subset import Options, Subsetter
    from fontTools.ttLib import TTFont
    from fontTools.varLib.instancer import instantiateVariableFont

    font = TTFont(src_path)
    if "fvar" in font:
        instantiateVariableFont(
            font,
            {"wght": 400, "FILL": 0, "GRAD": 0, "opsz": 24},
            inplace=True,
        )

    opts = Options()
    opts.recalc_timestamp = False
    opts.recalc_bounds = True
    opts.recalc_average_width = True
    opts.hinting = False
    opts.desubroutinize = False
    opts.layout_features = []
    opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    opts.notdef_glyph = True
    opts.notdef_outline = True
    opts.drop_tables += ["DSIG", "GSUB", "GPOS", "GDEF", "STAT", "fvar", "gvar", "avar"]

    subsetter = Subsetter(options=opts)
    subsetter.populate(unicodes=unicodes)
    subsetter.subset(font)

    if "head" in font:
        font["head"].created = 3800000000
        font["head"].modified = 3800000000

    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    font.save(dst_path)
    font.close()


def write_manifest():
    lines = []
    for name in sorted(REQUIRED_FILES):
        p = os.path.join(FONTS_DIR, name)
        if not os.path.isfile(p):
            raise FileNotFoundError(f"Missing required asset before manifest write: {p}")
        digest = sha256_file(p)
        lines.append(f"{digest}  {name}\n")
    with open(MANIFEST_PATH, "w", encoding="utf-8", newline="\n") as f:
        f.writelines(lines)
    for name in REQUIRED_FILES:
        p = os.path.join(FONTS_DIR, name)
        print(f"  {name:10s}: {os.path.getsize(p):9d} bytes  sha256={sha256_file(p)[:16]}...")
    print(f"[gen_font_assets] wrote {MANIFEST_PATH}")

def generate_assets(sans_src=None, mono_src=None, cjk_src=None, icons_src=None, icons_only=False):
    os.makedirs(FONTS_DIR, exist_ok=True)

    if not icons_only:
        sans_path = sans_src or find_existing(SANS_CANDIDATES)
        mono_path = mono_src or find_existing(MONO_CANDIDATES)
        if cjk_src:
            cjk_path, cjk_idx = cjk_src, (2 if cjk_src.endswith(".ttc") else -1)
        else:
            cjk_path, cjk_idx = find_existing(CJK_CANDIDATES)

        sans_out = os.path.join(FONTS_DIR, "sans.ttf")
        mono_out = os.path.join(FONTS_DIR, "mono.ttf")
        cjk_out = os.path.join(FONTS_DIR, "cjk.ttf")

        print(f"[gen_font_assets] sans.ttf <- {sans_path}")
        subset_font(sans_path, sans_out, build_sans_unicodes(), font_number=-1)

        print(f"[gen_font_assets] mono.ttf <- {mono_path}")
        subset_font(mono_path, mono_out, build_sans_unicodes(), font_number=-1)

        print(f"[gen_font_assets] cjk.ttf  <- {cjk_path} (index={cjk_idx})")
        subset_font(cjk_path, cjk_out, build_cjk_unicodes(), font_number=cjk_idx)

    icons_path = icons_src or find_existing(ICONS_CANDIDATES)
    icons_out = os.path.join(FONTS_DIR, "icons.ttf")
    print(f"[gen_font_assets] icons.ttf <- {icons_path}")
    instantiate_and_subset_icons(icons_path, icons_out, ICON_UNICODES)

    write_manifest()


def check_assets():
    errors = []
    if not os.path.isfile(MANIFEST_PATH):
        print(f"ERROR: missing font manifest {MANIFEST_PATH}", file=sys.stderr)
        return 1

    manifest = {}
    with open(MANIFEST_PATH, "r", encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) != 2 or len(parts[0]) != 64:
                errors.append(f"manifest.sha256:{lineno}: malformed line")
                continue
            manifest[parts[1]] = parts[0].lower()

    for name in REQUIRED_FILES:
        path = os.path.join(FONTS_DIR, name)
        if not os.path.isfile(path):
            errors.append(f"missing required asset: assets/fonts/{name}")
            continue
        size = os.path.getsize(path)
        limit = SIZE_LIMITS[name]
        if size == 0:
            errors.append(f"assets/fonts/{name}: empty file")
        elif size > limit:
            errors.append(
                f"assets/fonts/{name}: size {size} exceeds budget {limit} bytes"
            )
        if name.endswith(".ttf"):
            with open(path, "rb") as f:
                magic = f.read(4)
            if magic not in VALID_SFNT_MAGICS:
                errors.append(
                    f"assets/fonts/{name}: invalid SFNT magic {magic!r}"
                )
        expected = manifest.get(name)
        if not expected:
            errors.append(f"assets/fonts/{name}: missing from manifest.sha256")
        else:
            actual = sha256_file(path)
            if actual != expected:
                errors.append(
                    f"assets/fonts/{name}: SHA-256 mismatch "
                    f"(expected {expected[:16]}..., got {actual[:16]}...)"
                )

    extra = set(manifest.keys()) - set(REQUIRED_FILES)
    if extra:
        errors.append(f"manifest.sha256 contains unexpected entries: {sorted(extra)}")

    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1

    total = sum(os.path.getsize(os.path.join(FONTS_DIR, n)) for n in REQUIRED_FILES)
    print(
        f"[check-fonts] OK: {len(REQUIRED_FILES)} assets verified "
        f"(total {total // 1024} KiB)"
    )
    return 0


def main():
    parser = argparse.ArgumentParser(description="OS01 disk font asset pipeline")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--generate", action="store_true", help="Generate TTF assets and manifest")
    group.add_argument("--icons-only", action="store_true", help="Regenerate only icons.ttf and manifest")
    group.add_argument("--check", action="store_true", help="Verify assets against manifest.sha256")
    parser.add_argument("--sans", help="Override upstream Sans TTF path")
    parser.add_argument("--mono", help="Override upstream Mono TTF path")
    parser.add_argument("--cjk", help="Override upstream CJK TTF/OTF/TTC path")
    parser.add_argument("--icons", help="Override upstream Material Symbols Outlined TTF path")
    args = parser.parse_args()

    if args.generate or args.icons_only:
        generate_assets(args.sans, args.mono, args.cjk, args.icons, icons_only=args.icons_only)
        return check_assets()
    return check_assets()


if __name__ == "__main__":
    sys.exit(main())
