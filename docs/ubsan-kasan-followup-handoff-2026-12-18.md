# UBSan+KASan followup 交接文档（2026-12-18 暂停）

执行 plan：`docs/superpowers/plans/2026-12-18-ubsan-kasan-followup-plan.md`
（spec：`docs/superpowers/specs/2026-12-18-ubsan-kasan-followup-design.md`，
路线图 P1 收尾：栈/全局红区 + aarch64 双检查 + 12 次启动矩阵）。

本文档描述暂停点状态与全部取证，供下一会话直接续作。

## 1. 工作区与进度状态

- Worktree：`/home/aagu/OS01/.worktrees/san-followup`，分支 `feat/ubsan-kasan-followup`（master 落后 0 提交，BASE=32a309c1）。
- SDD 台账：`.superpowers/sdd/2026-12-18-ubsan-kasan-followup-plan/progress.md`（含全部 Ruling）。task-start/task-done 脚本按 executing-plans 流程使用。
- **Task 1（对象级排除）已完成并提交**：`0afde8d4` "build: derive sanitizer exclusions from checked source lists"。
  - 新增 `kernel/sanitizer-exclude.mk`（纯数据三组清单）+ `kernel/Makefile` 过滤/校验/规则生成块（include 点在 FLAGS_STAMP 规则之后，stamp 内容折叠 manifest 生效组）；`SANITIZER_EXCLUDE_FILE` 进了 `mk/project.mk` 的 `OS01_SUBMAKE_ALLOWED`（受控 sub-make 用 `MAKEOVERRIDES=` 剥命令行变量，必须白名单显式转发）。
  - 新契约测试 `qemutests/test_kernel_sanitizers.py::test_exclusion_manifest`（坏路径/分组互斥/清单驱动选项/stamp 失效/删 uaccess 必败/运行时无 asan 回调引用）。契约套件全绿。
- **Task 2（架构隔离）代码全部完成、测试全绿、未提交**，改动就在工作树（未 stash）：
  - 新增 `kernel/include/arch/kasan.h`（几何契约 + `arch_kasan_dump_shadow` 声明；aarch64 分支预填 `0xdffffc0000000000` 偏移，注明必须 `-mllvm -asan-mapping-offset=`）。
  - `kernel/include/kasan/kasan.h` 瘦身为架构中立 ABI（词表补 `0xcb`/`0xf9`，classify 相应补两行）。
  - `kernel/kasan/kasan.c`：去 `arch/x86_64/vmm.h`/`kernel_map` 引用，report 路径改调 `arch_kasan_dump_shadow(addr)`；`kasan_kunpoison_page` 用 `PAGE_2M_SIZE`。
  - `kernel/arch/x86_64/memory/kasan_shadow.c`：实现 `arch_kasan_dump_shadow`（原页表遍历诊断整体搬迁）；2 MiB 常量全部改 `PAGE_2M_SIZE`/`PAGE_2M_MASK`。
  - `kernel/Makefile`：三元组重定向加 `ARCH=x86_64` 门。
  - 新契约 `test_runtime_is_arch_neutral`（kasan.o 未定义符号无 `kernel_map`/有 `arch_kasan_dump_shadow`；KASan 对象反汇编无 `%fs:`、含 `dffffc0000000000`）。`make test-kernel-sanitizers-contract` 全绿（4 tests OK）。
  - **未做**：live probe 复验（被下述 blocker 挡住）→ 未提交。

## 2. Blocker：kasan live probe 启动即崩（排查到一半）

### 2.1 症状（100% 复现，地址逐字节一致）

`make test-kernel-sanitizers`（OS01_SANITIZER_LIVE=1）的 kasan 探针镜像启动到
`pmm_init → slab_init` 时 #PF：

```
do_page_fault(14),ERROR_CODE:0x0,RSP:0xffff8000006a77c8,RIP:0xffff800000408cac
cr2=0xffffec20000e29ff
backtrace: slab_init(+1596) ← pmm_init ← x86_64_boot_memory ← kernel_main
```

- cr2 是影子读：`shadow(va)=(va>>3)+0xdffffc0000000000` → 被检指针 va=`0xffff810000714ff8`，
  = direct map 基址 + `0x100000714ff8`（≈17.6TB，多余 bit40）。
  合法指针应是 `0xffff800000714ff8`（RAM ~7.4MB 处）。
- 故障指令是**标准 inline 影子检查**：`shrq $3,%r15; movabsq $0xDFFFFC0000000000,%rax; cmpb (%r15,%rax)`——编译器常量正确，是**数据指针本身坏**。
- rbx 的来源链（slab_init 内）：`callq *%rax; leaq (%rax,%r13),%rbx; subq 0x8(%r12),%rbx; …; shrq $0x1b; shlq $3; addq (%r15),%rbx` —— 即 `Phy_to_2M_Page` 宏形状（`pages_struct + ((pa - pages_struct[0].phy_address)>>21)`，/2^24*8 是强度削减）。疑似 `PMMngr.end_of_struct` 或 `pages_struct[0].phy_address` 带 bit40 垃圾。
- Phase-1 静态影子窗只覆盖 shadow base 起 1GiB；bit40 偏移的影子 VA 落在窗外 → err=0 读 #PF。影子机制只是第一现场，根因是指针构造。
- ubsan 探针本身没测到真失败：首跑被端口 2222 冲突挡住（`hostfwd tcp:127.0.0.1:2222-:22` 硬编码于 run.mk `QEMU_NETDEV_USER_ARGS`）。并发 QEMU 时要用 `QEMU_NETDEV_USER_ARGS="user,id=net0"` 覆盖掉 hostfwd。

### 2.2 已排除 / 已证实

1. **不是 Task 2 的回归**：Task-1-only 提交 `0afde8d4` 强制重建（`rm -rf build/x86_64-clang/{kernel,artifacts/kernel,image}/san-kasan` 后真实编译 420 个对象）boot 同样崩，地址全同。
2. **首轮"四提交 bisect"全部无效**：那些 boot 跑的都是同一个 22:58 的陈旧二进制。根因是 **make 目标按字符串匹配且规则目标是绝对路径**——shell 里写相对路径 goal，文件存在→`无需做任何事`，不存在→`没有规则可制作目标`，两次都绕过真实构建。qemutests 套件传绝对路径所以一直正常。**以后凡手测一律绝对路径 + 先 rm 三个 san-kasan 目录。**
3. 编译器 ABI 取证（Task 0）：clang 23.1.7 小样本 x86/aarch64 两 triple 的 kernel-address 产物正常（`.init_array.1`、`__asan_{un,}register_globals`、栈红区 f1/f8/f3、alloca 0xca/0xcb、影子常量 0xdffffc0000000000 正确内联）；故障点反汇编的常量也对。**编译器插桩本身没坏。**
4. 6ebbb259（.bss 清除）最初怀疑，但其父提交 66b0dcc5 的"测试"也是陈旧二进制，未真测；KASan 静态表是 `.text.head` PROGBITS，不在 [_bss,_ebss)。

### 2.3 待查假设（按优先级）

1. **clang 23.1.5 → 23.1.7 工具链漂移**（最可能）：sanitizer v1 在 2026-11-22 用 23.1.5 验证过 live 双探针；本机现已 23.1.7（Arch rolling；`pacman -Q clang` = 23.1.7-2；`/var/log/pacman.log` grep "upgraded clang/llvm" 无输出——升级时间待另证）。CI 容器 os01-ci 的工具链是钉死的，CI 绿与此假说相容。repo 已有先例：aarch64 clang23 busybox wget 误优化（BB_GLOBAL_CONST）。
   - 证伪/证实路径：装/借一个 clang 23.1.5（或 docker 跑 os01-ci 容器镜像）重建 0afde8d4 或 BASE 的 san-kasan 镜像 boot。
2. **master 11-22 之后某提交引入的内核回归**（次优先）：还没真测过 pristine BASE（32a309c1）。测法：stash Task 2 → `git checkout 32a309c1` → rm 三目录 → **绝对路径** make → boot（BASE 的 image 规则对绝对 goal 一样可用，v1 套件当年就是这么跑的）。
3. **本机 QEMU 11.1.4 环境**：可能性低（故障在内核数据构造，不在设备面）。

### 2.4 若确认是工具链/既有回归的处理建议

- 若是 clang 23.1.7 误优化/语义变化：定位具体变化点（对比 23.1.5 与 23.1.7 的 slab_init 反汇编——`llvm-objdump -S --start-address=0xffff800000408670` 有 -g 行信息可对源码；symbolizer 目前 `??:0:0`，可试 `llvm-symbolizer --obj=... --functions=linkage --inlines` 或 objdump -S 源码交错），再决定是内核防御性修复还是 flag 适配（如 `-fno-strict-aliasing` 已有、试 `-fno-lto`类/特定 -mllvm 开关）。**这不属于本 plan 的任务范围，修完才继续 Task 2 的 live 复验。**
- 若是 master 既有内核 bug：按 bisect 到引入提交，单独立项修复；本 plan 的 live 验收全部被挡，Tasks 4-8 无法开始。

## 3. 执行前取证（已归档）

`.superpowers/sdd/2026-12-18-ubsan-kasan-followup-plan/evidence/`：

- `pre-flight.md`：编译器 ABI 样本结论（x86 偏移 0xdffffc0000000000 无需 override；**aarch64 默认偏移 1<<36 不可用，必须 -mllvm -asan-mapping-offset=0xdffffc0000000000**；描述符表 64B 步距 8 字段；ctor 在 `.init_array.1`→`asan.module_ctor`，dtor 在 `.fini_array.1`）；双开现状（KERNEL_VARIANT 塌缩 san-kasan、IMAGE_VARIANT 两词、image.mk 覆盖警告——既有行为，保留）。
- `compiler/`：sample.c + 两 triple × stack/globals/both 六个 .o + IR/readelf/nm 转储。
- `baseline/`：x86 普通 kernel.bin sha256=6e3daf8d…（两次构建逐字节一致）、disk.img sha、boot log（到 DHCP 无异常）；aarch64 kernel.elf=2ec4fdf0…、disk.img=b5eae251…、boot log（到 BusyBox/ash）。SAN_USER_OK 标记是 Task 8 才引入的，基线里没有属正常。
- `boot-probe.sh`：单探针 boot 助手（注意其调用姿势：`boot-probe.sh "KERNEL_KASAN=1" kasan <log>`，NAME 用 ubsan/kasan 裸值）。

## 4. 环境备忘（本 worktree 专有）

- 环境搭建已完成：submodule 本地引用 init（zstd/lz4/tinycc/dte/mbedtls 走 cp -a 浅克隆复制），`make lib` 已跑，`make test-host` 基线绿（EXIT=0）。
- QEMU 收尸：`pkill -9 "qemu-system-x86"`（comm 截断 15 字符，**不要** `-f`——会匹配自己的 shell 命令行自杀）；镜像写锁冲突=有孤儿 qemu，先收尸再 boot。
- aarch64 基线 boot：`setsid bash -c '( sleep 600 ) | timeout 900 make PROFILE=aarch64-clang run-aarch64-uefi DISPLAY=none'` 后台跑（TCG 慢）；DISPLAY=none 只影响 -display，**别把 AARCH64_QEMU_DISPLAY 设成 none**（-device 不认）。
- 主仓 `/home/aagu/OS01` 没有 san-* 镜像可当对照（只有 normal/selftest/systest）。

## 5. 续作清单（按序）

1. 按 §2.3 先裁决 blocker（23.1.5 对照 or pristine BASE 强制重建）。
2. 裁决后：若需内核/工具链修复，独立小步修复 + 记 changelog；否则直接续。
3. Task 2 收尾：live 双探针绿 → 提交 `refactor: isolate architecture shadow diagnostics`（当前改动 5 文件 + 1 新增，见 §1）。
4. Task 3-8 按 plan 继续；Task 3 新增 hosttests/cases/test_kasan_boundaries.c 记得 `config/test-scenarios.json` 登记 + `make regen-test-catalog`，fresh 场景先 `make lib`。
5. 每 task 完成跑 `make test-kernel-sanitizers-contract`（Task 4/5 起加 `&& make test-kernel-sanitizers`），task-done 记台账。
