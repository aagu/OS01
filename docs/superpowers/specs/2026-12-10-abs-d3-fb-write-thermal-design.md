# ABS-D3 帧缓冲写入视图与 thermal 归位设计

## 目标与现状

[路线图 ABS-D3](../../../docs/roadmap.md) 包含两个可独立验收的改动。帧缓冲写入视图归入共享协调器，三个帧缓冲弱定义退出内核构建。共享 thermal 缓存归入中立驱动目录，保留采样、发布和启动行为。

当前两个架构的 `OS01_HAS_FB_WRITER_LEASE` 都是 1。`arch_fb_write_begin/end` 的 x86_64 强实现和 aarch64 实际编译到的弱实现都使用 lease。aarch64 在早期映射成功后先发布 GOP snapshot，再绘制 boot logo。aarch64 也已有 BCM2712 温度后端，所以 thermal 迁移须同时保留 x86 DTS 和 aarch64 的强实现。

## 帧缓冲写入视图

- 把 `struct fb_write_view` 和 `int fb_write_begin(struct fb_write_view *view)`、`void fb_write_end(struct fb_write_view *view)` 暴露在 `kernel/include/driver/fb_state.h`，唯一强实现放在 `kernel/driver/fb_state.c`。移除旧 `arch/fb_write.h`、中立弱实现文件和 x86_64 转发文件。logo 直接包含协调器头和 `arch/identity.h`，aarch64 boot 源直接包含 `arch/identity.h`。
- 视图由调用方清零和持有。每个成功的 begin 在同一作用域内匹配一个 end，活跃视图禁止复用或嵌套。调用方持 `Pos.lock` 串行化整个 begin、绘制、end 区间。begin/end 自身不获取该锁。协调器 lease 提供准入和排空，不序列化普通写者。boot logo 沿用 `Pos.lock` 在外、协调器锁在内的锁顺序，并保留字标、架构标题和控制台光标行为。NULL begin 返回 `-EINVAL`，NULL end 无操作。
- 当 `OS01_HAS_FB_WRITER_LEASE=1` 时，begin 以 generation 0 调用 `fb_writer_begin(&view->lease, 0)`。协调器未初始化、过渡中或缺映射时的 `-EAGAIN`、后端失败的 `-EIO`、当前有 owner 的 `-EBUSY` 原样返回；这些路径均停在 lease 层，包含 `Pos` 仍有有效映射的情形。已发布初始映射但没有可切换模式后端（例如 GOP/RAMFB）仍走 lease，故路由由 capability 决定。
- lease 成功时 `snap` 指向视图内的 `lease.snapshot`，`addr` 取 snapshot 地址。宽、高各自优先取 snapshot 的非零值，缺失时各自取对应且为正的 `Pos` 值。无可用地址或任一轴无有效几何时先释放 lease，再返回 `-ENODEV`。视图失效时 `snap/addr/xres/yres` 清零、`lease.held` 为 false；调用方在 begin 失败后可以安全调用 end。end 释放所持 lease 并使视图失效。
- 当 `OS01_HAS_FB_WRITER_LEASE=0` 时，同一 API 在非空 `Pos.FB_addr` 且两轴均为正时直接提供地址和几何，`snap=NULL`、`lease.held=false`。否则返回 `-ENODEV`，视图失效。end 只使视图失效。现有生产 profile 保持原有 capability 值。
- 保留 `printk.c` 直接使用低层 writer lease 的行为及 `PRINTK_FB_WRITER_LEASE` 到 `OS01_HAS_FB_WRITER_LEASE` 的映射。在常规宿主验收中加入持久的编译产物回归保护，验证同一生产 TU 的 capability 1/0 构建分别有/无 lease 符号引用。沿用 `test-driver-model-boundary` 的 `neutral_kernel_arch_ifdef` 结构门禁，拦截该文件对 `__x86_64__` 或 `__aarch64__` 的裸预处理条件。panic、gfx、控制台滚动的调用契约保持原状。

将 logo 直接改用低层 lease 会把几何回退和视图生命周期移给调用者。把已有协调器的错误当成直绘许可则会绕过 owner 和 modeset 排空。由共享层根据 capability 选择路径，可以保留现有准入语义和无 lease 构建的直接写入路径。

### RGB32 拷贝

保留 `<arch/fb_copy.h>` 的外部签名和几何帮助函数。通过现有 arch 源发现使每个内核链接一个强 `fb_copy_rgb32`。x86_64 保留当前实现和 4 字节对齐时的 volatile 32 位顺序写、非对齐时的 memcpy。aarch64 的实现放在 `kernel/arch/aarch64/driver/fb_copy.c`，继续使用 memcpy。架构中立调用者继续走同一接口，host 的局部替身可照常使用。选择按架构强链接，把缺少实现暴露在链接期，同时保留中立代码的统一调用点。

## Thermal 缓存

- 将 `kernel/arch/thermal.c` 迁移到 `kernel/driver/thermal.c`。在 `NEUTRAL_KERNEL_C_SOURCES` 原位置把 `arch/thermal.c` 就地替换为 `driver/thermal.c`，保留链接段注册顺序，并更新宿主测试 `thermal_production.o` 的依赖。两套架构的后端继续按各自 arch 源目录发现。
- 保留 `<arch/thermal.h>` 现有声明、样本布局、枚举和三个后端 hook。该头继续承载共享采样协议和架构 hook，本次迁移聚焦缓存 TU。保留弱默认的完整 unsupported 样本和空 worker，供仅链接缓存的宿主测试使用。两套内核的强后端及其平台判断照常生效。
- 保留 per-CPU 分配和同步、整样本发布、pre-init 和越界的 unsupported 样本、stale 判定、依赖 `clocksource` 的可选 STORAGE initcall 和原 worker 启动时机。`/proc/thermal` 与 monitor 输出契约保持原状。
- 更新受迁移影响的现行结构、架构及 framebuffer 文档。路线图状态以实施验收结果为准。

## 验收

1. 两套内核构建和最终 ELF 校验确认各有一份强 `fb_write_begin/end` 和 `fb_copy_rgb32`，无旧 `arch_fb_write_begin/end`。共享 thermal 缓存各链接一次，三个 arch thermal hook 由当前生产架构的强定义解析。旧 framebuffer 写入文件、旧 thermal 路径及其显式源项均已移除。
2. 扩展现有宿主测试验证实际 `fb_state.c` 的两个 capability 配置。lease 配置覆盖早期映射、无可切换后端但有 snapshot、逐轴回退、失效时归还 lease、准入错误原样返回，以及 end 后可完成 drain。无 lease 配置覆盖直接写入视图、无地址和任一非正轴拒绝、end 清零。保留 x86 宽写回归，并用生产 aarch64 拷贝实现验证 memcpy 的对齐、非对齐和边界行为。
3. 现有 x86_64 thermal fixup、affinity、decode 及 monitor procfs 宿主用例通过，aarch64 thermal decode 和 DTB 宿主用例通过。编译产物检查覆盖 capability 开关两个值，现有结构门禁的负例验证能拦截 printk 中故意恢复的裸架构条件。
4. x86_64 `make PROFILE=x86_64-clang test-qemu SUITE=gfx` 通过。aarch64 `make PROFILE=aarch64-clang test-aarch64-boot-logo` 通过，保留 RAMFB 字标像素与架构标题、无 framebuffer 负例和该目标既有检查。留存运行结果作为验收记录。
