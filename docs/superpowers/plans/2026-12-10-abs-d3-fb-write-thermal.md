# ABS-D3 帧缓冲写入视图与 thermal 归位实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking.

**目标**　删除帧缓冲弱门面，将共享 thermal 缓存放入驱动目录，保留双架构行为。

**架构**　`fb_state.c` 持有写入视图 API，按现有 capability 选择协调器 lease 或直绘。两个架构各提供一个强 RGB32 拷贝实现。thermal 只迁移共享缓存 TU，由现有架构后端提供硬件采样。

**技术**　内核 C、GNU Make、宿主测试目录、ELF 符号检查、QEMU/QMP。

**Spec**　[ABS-D3 设计](../specs/2026-12-10-abs-d3-fb-write-thermal-design.md)

## 全局约束

- x86_64、aarch64 生产 profile 均保持 `OS01_HAS_FB_WRITER_LEASE=1`。无 lease 构建通过显式 capability 0 验证。
- 调用方持 `Pos.lock` 串行化整个 begin、绘制、end 区间。begin/end 自身不获取该锁。
- 视图成功时由调用方持有 lease，失败和 end 后清除 `snap/addr/xres/yres`，`lease.held=false`。保留准入错误、逐轴正值回退和原有像素行为。
- 保留 thermal UAPI、initcall 顺序和两个后端硬件行为。`docs/archive/`、`docs/superpowers/` 为只读归档。
- 从仓库根运行命令。新工作树按 `AGENTS.md` 初始化依赖，x86 首次运行宿主测试前先跑 `make PROFILE=x86_64-clang lib`。以正常 profile 构建，使用各 profile 独立输出目录。

## 评审关注点

1. GOP/RAMFB 已发布映射但未注册 modeset backend，仍须发 lease；在过渡、故障及 owner 条件下即使有可用的 `Pos` 也必须拒绝。见任务 2 的准入用例。
2. snapshot 单轴缺失、`Pos` 单轴为负以及拒绝后再次 end，都不能留下 live 视图或阻塞 drain。见任务 2 的几何与失效用例。
3. capability 0 的地址和尺寸取自 `Pos`，无 snapshot。aarch64 拷贝使用哨兵验证越界。见任务 2 的第二个宿主二进制。
4. printk 在同一宿主架构的 capability 1/0 编译结果中须实际启用和禁用 lease，裸条件仍由现有静态门禁拒绝。见任务 2 的产物和审计用例。
5. 迁移 thermal 后，两套内核仍链接强后端，只有缓存的宿主 fixture 仍能读到 unsupported 样本。见任务 1 的宿主/ELF 验收。

## 任务 1　迁移共享 thermal 缓存

**文件**

- 迁移 `kernel/arch/thermal.c` 到 `kernel/driver/thermal.c`。
- 修改 `kernel/Makefile`、`kernel/include/arch/thermal.h`、`kernel/arch/x86_64/cpu/thermal.c` 中的现行路径或说明。
- 修改 `hosttests/mk/monitor.mk`、`hosttests/cases/test_monitor_procfs.c`、`hosttests/mock/procfs_test_runtime.h`。在 `docs/structure.md` 登记共享驱动位置。

**接口**　沿用 `thermal_subsys_init`、`thermal_publish`、`thermal_publish_sample`、`thermal_read`、`arch_thermal_init`、`arch_thermal_read`、`arch_thermal_start_worker` 及 `struct thermal_sample`。

- [ ] 建立基线。用下列宿主命令确认现有缓存 stub、procfs 输出和两套后端相关回归通过。
- [ ] 原样迁移缓存及其可选 STORAGE initcall，只修订文件说明。将 `NEUTRAL_KERNEL_C_SOURCES` 的 `arch/thermal.c` 原位替换为 `driver/thermal.c`，保留相对排序。把 `thermal_production.o` 的源依赖改到新路径。更新头、后端与 fixture 中的路径说明，保留 ABI 声明、三个弱 hook、生产后端、启动及采样逻辑。
- [ ] 再运行宿主测试并构建双架构 kernel。要求所有选择的测试退出 0，`llvm-nm -P --defined-only` 在两份最终 ELF 中各显示一份 `thermal_read T ...` 强定义，`thermal_subsys_init` 及三个 `arch_thermal_*` 同样各一份。对两套构建的 `kernel/driver/thermal.o` 确认缓存定义，对对应 `kernel/arch/<arch>/cpu/thermal.o` 确认三个强 hook，并检查 Makefile 中共享源项只出现一次。

```sh
make PROFILE=x86_64-clang test-thermal-host
make PROFILE=x86_64-clang test-monitor-host CASE=procfs
tools/tests/os01-test run --profile x86_64-clang test_aarch64_thermal_decode
tools/tests/os01-test run --profile x86_64-clang test_aarch64_thermal_dtb
make PROFILE=x86_64-clang kernel
make PROFILE=aarch64-clang kernel
```

- [ ] 单独提交 thermal 迁移及其构建、fixture 接线和结构文档。

## 任务 2　统一写入视图，加固 framebuffer 回归

**文件**

- 修改 `kernel/include/driver/fb_state.h`、`kernel/driver/fb_state.c`、`kernel/driver/logo.c`、`kernel/arch/aarch64/boot/main.c` 和 `kernel/Makefile`。
- 删除 `kernel/include/arch/fb_write.h`、`kernel/driver/arch_fb_write.c`、`kernel/arch/x86_64/platform/fb_write.c`。
- 新增 `kernel/arch/aarch64/driver/fb_copy.c`，更新 `kernel/include/arch/fb_copy.h`、`kernel/include/arch/x86_64/fb_copy.h` 和 `kernel/arch/x86_64/driver/fb_copy.c` 的实现说明。
- 扩展 `hosttests/cases/test_fb_state.c`，新增 `hosttests/cases/test_fb_write_no_lease.c`，修改 `hosttests/mk/display.mk`、`hosttests/mk/libc.mk`、`config/test-scenarios.json` 及目录生成产物。
- 修改 `qemutests/test_driver_model_boundary_audit.py`，在 `docs/arch.md`、`docs/driver/driver.md`、`docs/structure.md` 更新现行说明。

**接口**　`int fb_write_begin(struct fb_write_view *view)`、`void fb_write_end(struct fb_write_view *view)`，字段为 `fb_lease_t lease`、`const struct fb_snapshot *snap`、`uint32_t *addr` 和 `uint32_t xres, yres`。保留 `void fb_copy_rgb32(void *dst, const void *src, size_t bytes)`。

- [ ] 扩展 `test_fb_state`，复用其 runtime fixture。新用例像 logo 一样持有 `Pos.lock` 调用视图 API，在锁外设置 owner 或调用可能获取该锁的状态操作。在 `TEST_LIST_BEGIN` 中保留 `test_headless_before_bootstrap` 第一，紧接着注册 `test_fb_write_view_admission`，使其未初始化断言发生在任一 bootstrap 前。其余状态转换按用例重新 bootstrap。显式初始化 mock 的 `Pos.lock`，仅还原测试改动的地址和几何字段。
  - `test_fb_write_view_admission` 用两个不同 backing buffers，且每个拒绝场景均有非空、两轴为正的 `Pos`，以捕捉错误的直绘回退。检查未初始化、bootstrap 后未发布映射、transition 期间均为 `-EAGAIN`，发布映射后即使 `fb_has_backend()==false` 仍成功，且 `addr` 指向 snapshot，`snap == &view.lease.snapshot`。设置 owner 后为 `-EBUSY`，释放后再触发 `fb_mark_failed()` 并检查 `-EIO`。失败场景预先填充可观察字段，断言清零、`lease.held == false`、活动 writer 数仍为 0，随后可以调用 end。成功路径也在 end 后直接断言四个字段清零和 `!lease.held`。
  - `test_fb_write_view_geometry_and_drain` 分别用 snapshot 640×0、0×480 与 `Pos` 800×600，预期 640×600、800×480。缺失轴对应的 `Pos` 为负时预期 `-ENODEV`、失效视图且活动 writer 数为 0。成功时用 `fb_transition_begin(true)` 观察 `-EBUSY`，end 后同一调用成功并匹配 `fb_transition_end()`。断言 `fb_write_begin(NULL) == -EINVAL`，执行 `fb_write_end(NULL)`。
  - 扩展现有 `test_transition_drains_frame`。worker 在 `Pos.lock` 下用新视图 begin/end 持有一个活动 writer，保留其低层 lease probe 观察过渡。主线程仍用 `fb_transition_begin(false)` 实际排空，确认进入 drain 前活动计数为 1，worker 观察到过渡才释放视图，随后 transition 成功、活动计数归零。即使 begin 失败，worker 也到达启动 barrier 让主线程能报告错误并 join。
- [ ] 新增 `test_fb_write_no_lease` 及场景 `display.fb.write_no_lease`，按 `test_ext2_bmap` 示例使用 `@os01-test` 与生成链接组。用 `LINK_CFLAGS_fb-write-no-lease` 复用 `FB_STATE_HOST_CFLAGS` 并附加 `-DOS01_HAS_FB_WRITER_LEASE=0`。用生成链接组加入同样 flags 编译的 `fb_state_no_lease.o`、`fb_resolution_runtime.o` 和从生产 aarch64 源宿主编译的 `fb_copy_aarch64_production.o`。测试用工程的宿主测试框架并将场景加入 `config/test-scenarios.json`。
  - `test_fb_write_direct` 不 bootstrap，正常映射和正几何时检查 `addr == Pos.FB_addr`、`snap == NULL`、`!lease.held`、尺寸相等。分别置空映射、宽为 0、高为负，期望 `-ENODEV`、失效视图和没有活动 writer。end 清四个可观察字段。
  - `test_aarch64_fb_copy_bounds` 执行 8 字节对齐拷贝、偏移 1 后 7 字节拷贝和零长度拷贝，检查有效区逐字节匹配，邻接哨兵保持原值。编译并调用生产函数。
- [ ] 先提供 aarch64 强 `fb_copy_rgb32`（包含 `<arch/fb_copy.h>` 与 `<string.h>`，调用 `memcpy(dst, src, bytes)`），让无 lease fixture 能找到真实 copy TU。运行 `make regen-test-catalog`，再分别用下文选择器运行 `test_fb_state` 与 `test_fb_write_no_lease`。新增 API 前，两条命令均应因视图类型或视图 API 缺失失败。
- [ ] 将视图类型和声明搬入 `driver/fb_state.h`。在 `fb_state.c` 显式包含 `arch/features.h`，在现有 writer lease 函数之后实现强 `fb_write_begin/end`。begin 对非空视图先清可观察字段和 held，以 `#if OS01_HAS_FB_WRITER_LEASE` 选择 spec 的 lease 或直绘规则。几何无效的 lease 路径调用 end 统一释放与失效。end 仅在 capability 1 调用低层释放，两种配置都清字段。保持现有低层协调器实现。
- [ ] 同一变更中把 logo 换到新 API 和显式 identity include，将 aarch64 boot 的旧 include 换成 `<arch/identity.h>`，删除两个旧 TU、旧头及共享清单项。沿用架构 driver wildcard 与现有 x86 host-wide-copy 链接，生产每个架构只链接自己的实现。
- [ ] 在 `hosttests/mk/libc.mk` 中显式以 capability 1 构建原 `printk_production.o`，共享依赖和 flags 加 capability 0 的独立 `printk_no_lease_production.o`。将检查接成现有 `test_aarch64_color_printk_abi.elf` 的 order-only phony 前置条件，两个生产对象是检查目标的普通依赖，只有 capability 1 对象进入原 ELF 链接。用宿主 `$(NM_TOOL) -u -P` 的首列，逐个验证 `fb_writer_begin`、`fb_writer_end` 均只在 capability 1 对象出现，读取失败时检查也失败。两个对象都把 `arch/features.h` 和 `hosttests/mk/libc.mk` 作为普通前置项，C 源仍是第一个前置项，以便修改编译选项后正确重编。用隔离临时副本和空 host-test 输出目录，将 capability 0 对象改按 1 编译，确认因关闭对象意外含 lease 引用而失败，再恢复并确认通过。为现有 driver-model boundary 审计添加 printk fixture，分别恢复 `#ifdef __x86_64__` 和 `#if defined(__aarch64__)`，预期 `neutral_kernel_arch_ifdef`。沿用现有结构审计豁免与入口。
- [ ] 更新现行文档，`docs/arch.md` 将写入视图从架构门面表移到共享实现说明；其他两份文档改为双强 copy 实现和新的 driver 布局。运行以下回归。宿主用例、审计、场景与目录检查全部退出 0。

```sh
tools/tests/os01-test run --profile x86_64-clang test_fb_state
tools/tests/os01-test run --profile x86_64-clang test_fb_write_no_lease
tools/tests/os01-test run --profile x86_64-clang test_fb_writers
tools/tests/os01-test run --profile x86_64-clang test_aarch64_color_printk_abi
python3 -m unittest qemutests.test_driver_model_boundary_audit
make PROFILE=x86_64-clang test-driver-model-boundary test-assertion-policy
make check-scenarios check-test-catalog
```

- [ ] 单独提交 framebuffer、回归保护及对应现行文档，执行任务 3 前保留失败时可定位的构建和测试日志。

## 任务 3　双架构集成验收

**文件**　以两个正常 profile 的 `build/<profile>/kernel/kernel.elf` 和 QEMU 归档为证据。验收通过后更新 `docs/roadmap.md` 的任务状态和 `docs/changelog.md` 的闭环条目。

- [ ] 执行 `make PROFILE=x86_64-clang kernel` 和 `make PROFILE=aarch64-clang kernel`。在默认构建目录运行下列检查，额外核对各架构的 `kernel/arch/<arch>/driver/fb_copy.o` 给出 `fb_copy_rgb32 T`，且四个已迁移/删除源路径从工作树消失。

```sh
set -e
for profile in x86_64-clang aarch64-clang; do
    symbols=$(llvm-nm -P --defined-only "build/$profile/kernel/kernel.elf")
    printf '%s\n' "$symbols" | awk '
        BEGIN {
            split("fb_write_begin fb_write_end fb_copy_rgb32 thermal_read thermal_subsys_init arch_thermal_init arch_thermal_read arch_thermal_start_worker", names)
            for (i in names) required[names[i]] = 1
        }
        $1 in required { seen[$1]++; if ($2 != "T") bad = 1 }
        $1 ~ /^arch_fb_write_(begin|end)$/ { bad = 1 }
        END {
            for (name in required) if (seen[name] != 1) bad = 1
            exit (bad ? 1 : 0)
        }'
done
test ! -e kernel/driver/arch_fb_write.c
test ! -e kernel/include/arch/fb_write.h
test ! -e kernel/arch/x86_64/platform/fb_write.c
test ! -e kernel/arch/thermal.c
```

- [ ] 运行以下两套生产 QEMU 验收。x86 `gfx` 要求套件成功和归档中无失败项；aarch64 要求报告 `PASS: aarch64 boot logo suite`，归档包含 `fb-visible`、`logo`（字标像素和架构标题）及 `no-fb` 的通过证据。

```sh
make PROFILE=x86_64-clang test-qemu SUITE=gfx
make PROFILE=aarch64-clang test-aarch64-boot-logo
```

- [ ] 记录两套 ELF 检查、宿主回归和 QEMU 运行结果及归档路径。任何门禁失败继续诊断，未取得通过证据时保持路线图未闭环。全部通过后更新路线图该项及关联计数，并在 changelog 记具体通过项。
