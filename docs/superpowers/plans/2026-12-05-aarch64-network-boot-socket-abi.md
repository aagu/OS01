# aarch64 网络启动与 socket ABI Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 让 aarch64 产品内核在 QEMU virt 上通过 MMIO eth0 启动 lwIP 并提供 13 项 socket syscall，验证真实 EL0 fd 往返与无网卡降级。

**Architecture** 用现有 `ARCH_ENABLE_LWIP` 驱动产品编译门，复用共享 syscall 表、boot-5 服务入口和 VFS socket fd。单核 QEMU 测试用独立产品镜像及宿主本地 TCP 服务取证。

**Tech Stack** freestanding C、Clang/LLD、OS01 libc、lwIP netconn、QEMU UEFI/DTB、Python QEMU harness。

**Spec** [aarch64 网络启动与 socket ABI 设计](../specs/2026-12-05-aarch64-network-boot-socket-abi-design.md)

## Global Constraints

- aarch64 产品内核 `OS01_HAS_NET=1`，精简自测及 aarch64 裸编译头默认 0；`AARCH64_NET=on|off` 只选设备，默认 `off`。
- native 号固定为 52–64。共用 SVC/UAPI/libc；无网卡产品的合法 socket 请求返回 `ENETDOWN`，精简自测 SVC 为 `-ENOSYS`。
- PID 1 创建位于 lwIP 准备前，启动不等 DHCP。保持设备子系统依赖、x86_64 行为和架构中立的 lwIP/VFS 路径。
- 任务 2 单核取证。任务 3 负责 IRQ 唤醒与定时轮询回退的独立归因、全部 11 项、hostfwd 和双核验收。

## Review Focus

- 宿主编译以 x86 宏为默认，显式覆盖产品/精简矩阵，否则会误测 aarch64 配置 → 任务 1。
- 接口已建立但 DHCP 调用失败时保留可用 adapter 与静态地址；串口不能用这次启动通过有卡门禁 → 任务 2、3。
- 没有 NIC 但产品仍挂载根盘，`socket` 走 `ENETDOWN`，`getifaddr` 返回 0 → 任务 3。
- TCP 分段与时序变化下空读、I/O 和 poll 必须得出相同结论 → 任务 3。
- 探针的串口回显、提前退出或单方记录不能组成 PASS → 任务 3。

---

## 任务 1：接通构建门与 native syscall 表

**文件**

- 修改 `kernel/Makefile`、`kernel/arch/aarch64/make.config`、`kernel/include/arch/features.h`、`kernel/syscall/dispatch.c`。
- 修改 `hosttests/mk/sched.mk`、`hosttests/cases/test_syscall_dispatch.c`、`hosttests/cases/test_itimer_dispatch_a64.c`、`hosttests/cases/test_itimer_dispatch_frozen.c`、`qemutests/test_boot_facade_headers.py`。

**接口** `int64_t sys_net_dispatch(syscall_ctx_t *ctx)`、`bool syscall_has_handler(uint64_t nr)`、`const char *syscall_name(uint64_t nr)`。沿用全部原签名。

- [ ] **写红测。** 在 `test_syscall_dispatch.c` 将 `sys_net_dispatch` stub 的返回值改为专用 sentinel `-1012`（同步 `expected_return`）。共用 13 行 `{字面编号, SYS_*, "名称"}` 断言表，使用 spec 的 52–64。full 和 aarch64 product 对每行执行 `has_handler == true`、名称相等、`syscall_dispatch(&ctx) == -1012`，校验 `nr`、六个不同的参数、`arch_frame`、`suppress_writeback` 原样传入。删掉 subset 专门针对 socket 的缺项断言，保留 `arch_prctl`、高位号、越界号断言和非网络各组原有校验。将既有 `test_syscall_dispatch_subset` 的测试和 dispatch 对象都显式用 `OS01_SYSCALL_A64_SUBSET=1 OS01_HAS_NET=1 OS01_HAS_USERSPACE=1 OS01_HAS_VFS=1` 编译。将 itimer product 的两套编译参数也显式加 `OS01_HAS_NET=1`，调整其中 socket/getpeername 为存在；frozen 两套参数显式加 `OS01_HAS_NET=0` 并逐号校验 52–64 均无 handler/name、直接分派为 `-EINVAL`。真实 SVC 的 `-ENOSYS` 由 M4 用例验证。
- [ ] **运行红测。** 执行下列命令，预期 aarch64 product 在网络分派断言失败。

  ```sh
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_syscall_dispatch test_syscall_dispatch_subset test_itimer_dispatch_a64 test_itimer_dispatch_frozen"
  ```
- [ ] **启用产品门。** 在 `kernel/Makefile` 现有 aarch64 `ALL_CFLAGS` 分支加 `-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)`。保留现有源码及 lwIP 对象门控。分开 `dispatch.c` 的 x86-only misc block 与网络表项，网络表项用 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_NET`。同步两处构建注释和 `features.h` 能力注释，保留头的裸编译默认。SVC、UAPI 和 libc 沿用原版。
- [ ] **验证构建与分派。** 重新运行宿主命令，四项通过。在 `test_boot_facade_headers.py` 保留 aarch64 默认 0，补充显式 `-DOS01_HAS_NET=1` 时为 1 的编译探针。下面三个命令均应成功。对 `build/aarch64-clang/kernel/kernel.elf` 和 `build/aarch64-clang/kernel/m4-1/kernel.elf` 运行 `llvm-nm --defined-only`，确认产品的 `net_lwip_start`、`tcpip_init`、`sys_net_dispatch`、`virtio_net_mmio_init` 四符号存在，自测四符号全无。对应目录各自的 `.cflags` 分别应包含 `-DOS01_HAS_NET=1` 和 `-DOS01_HAS_NET=0`，把输出保留到验收记录。

  ```sh
  python3 -m unittest qemutests.test_boot_facade_headers
  make PROFILE=aarch64-clang aarch64-uefi-kernel
  make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest
  ```
- [ ] **提交** `feat(aarch64): enable product socket syscall ABI`。

## 任务 2：证明网卡接入并保留 DHCP 失败时的状态

**文件** 修改 `kernel/net/lwip.c`、`hosttests/cases/test_net_lwip.c`、`hosttests/mock/arch9/net_runtime.h`。复用 `kernel/init/{userspace,services}.c`、`kernel/net/net.c` 与既有子系统依赖。

**接口** `void net_lwip_start(void)` 及 `bool net_service_ready(void)` 维持原签名；产生日志 `net: %s netif up`、`net: %s dhcp_start rc=%d`。

- [ ] **用宿主夹具模拟 DHCP 失败。** 在 `net_runtime.h` 声明弱钩子 `err_t arch9_net_test_dhcp_result(void)` 和 `void arch9_net_test_warn(const char *fmt, ...)`。fake `dhcp_start(struct netif *)` 默认返回 `ERR_OK`，仅在提供钩子的测试里取注入值。把当前丢弃参数的 `log_warn` 宏接到可选捕获钩子，其他共享夹具的调用仍为空操作。只在 `test_net_lwip.c` 实现两钩子，用 `vsnprintf` 捕获消息、reset 时清空捕获记录及注入值。单个 eth0 建接口且注入 `ERR_MEM` 时，断言 DHCP 调用一次、`dev.adapter != NULL`、core ready 后 `net_service_ready()` 为真且 `net_default_ipv4()` 仍为 `10.0.2.15`，捕获一次 `net: eth0 dhcp_start rc=-1`。在无设备、全部建接口失败用例中断言 DHCP 调用次数为零。运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_net_lwip"`，预期失败在告警断言。
- [ ] **记录实际操作。** 在 `net_lwip_start()` 中，成功 `netif_add` 且 `netif_set_up` 后用 `log_info` 记录实际 `ndev->name`；实际调用 `err_t rc = dhcp_start(nif)` 后按 `ERR_OK`/其他值用 `log_info`/`log_warn` 输出同样字段。保留原 adapter 发布、静态回退和 `NET_ONLINE` 双条件。复跑宿主命令，确认失败注入、无网卡和多卡用例通过。
- [ ] **提交** `feat(net): report adapter and DHCP startup results`。

## 任务 3：用产品态探针验证有卡与无卡启动

**文件**

- 新增 `user/aarch64_net_boot_probe.c`、`qemutests/aarch64_network_boot.py`、`qemutests/test_aarch64_network_boot.py`。
- 修改 `user/apps.mk`、`mk/project.mk`、`qemutests/aarch64_uefi_smp.py`，更新测试 catalog 生成物。

**接口** 探针 `int main(int argc, char **argv)` 支持 `on PORT` 和 `off`。runner CLI 为 `--qemu --firmware --image --log-dir`，一次执行 on 和 off。解析函数 `validate_serial(text: str, mode: str) -> list[str]` 返回错误列表。扩展 `generate_diagnostic_dtb(..., gic_version=2, extra_qemu_args=())`，原调用默认参数不变。

- [ ] **固定镜像隔离。** 对 `user/apps.mk` 的 flat sources 增加 `AARCH64_NET_BOOT_TEST=1` 且 `RUNTIME_TARGET_user=aarch64-none-elf` 的探针纳入条件，普通产品和 x86 均排除。把 `AARCH64_NET_BOOT_TEST` 加入 `mk/project.mk` 的 `OS01_SUBMAKE_ALLOWED`，子 make 和镜像 manifest 使用同一发现结果。验收显式用专用 `AARCH64_BUILD_ROOT`，避免覆盖日常镜像和用户产物。
- [ ] **写串口判定单测。** 新建正向 on/off 样本及负向样本。为新 harness 单测添加 `TEST_MANIFEST`（`layer: harness`、`subsystem: test-framework`、`timing: strict`、`tier: pr`），执行 `make regen-test-catalog`，生成物随本任务提交。on 要求 PID 1 和 shell、MMIO eth0 注册与 `irq_mode=`、`eth0 netif up`、`eth0 dhcp_start rc=0`、`net: stack online with 1 active adapter(s)`，匹配完整日志记录中的消息字段。验证注册早于建接口、PID 1 早于建接口、建接口早于 DHCP、DHCP 早于 online。off 要求 PID 1、shell 和 `net: no network devices registered, skipping stack start`，拒绝任何 MMIO eth0 注册或 online。两模式各要求单独一行 `aarch64-net-boot: PASS mode=<on|off>` 和 shell 退出标记 `aarch64-net-boot-exit=0`。负向样本覆盖错误次序、缺失/重复标记、DHCP 非零、mode 错误、探针回显和 fatal；无宿主 TCP 证据也不能给出 on 模式最终 PASS。
- [ ] **写 EL0 断言。** off 验证 `socket(AF_INET, SOCK_STREAM, 0) == -1 && errno == ENETDOWN`，以及原始 `syscall(SYS_getifaddr, 0, 0, 0) == 0`。on 用 `<sys/time.h>` 的 `clock_gettime(CLOCK_MONOTONIC, …)` 和短间隔 `poll(NULL, 0, …)` 在 20 秒内将原始 `SYS_getifaddr` 对比 `inet_aton("10.0.2.20", …)` 得到的 `s_addr`。先以阻塞 socket 连接 `10.0.2.2:PORT`，由 runner 的启动总时限约束 connect。连接后用 `F_GETFL`、`F_SETFL` 置 `O_NONBLOCK` 并回读。断言 `read(fd, &byte, 1) == -1 && errno == EAGAIN`、`poll(POLLIN, 0)` 返回 0 且 `revents == 0`、`poll(POLLOUT, 0)` 报可写。普通 `write` 完整发送 ASCII `OS01-A64-REQUEST\n`，`poll(POLLIN)` 后用普通 `read` 精确匹配 `OS01-A64-REPLY\n`。收发共享一次 5 秒单调时钟截止时间，每次短 I/O 按字节数推进，`EAGAIN` 用剩余时限等待相应 poll，提早 EOF 算失败。用最多 3 字节的 read 主动覆盖分段读取。完成后 `close(fd) == 0`，立即断言 `read == -1/EBADF` 和该正 fd 的 `poll == 1` 且 `POLLNVAL`。每项失败输出步骤和 errno，全部通过再打印该模式 PASS。
- [ ] **接入 runner 并运行红测。** 由现有 `aarch64_user_runtime.qemu_command(..., writable=True, gic_version=2)` 生成单核启动参数。先将两个磁盘逐模式从同一个输入镜像复制到独立日志目录。on 在宿主 `127.0.0.1:0` 先 listen，传已分配的十进制端口给探针，宿主收到完整固定请求之后才发送固定应答。使用两段 send 并保持连接直到 guest close 或超时，记录实收实发字节。将 `-global virtio-mmio.force-legacy=off -device virtio-net-device,netdev=net0 -netdev user,id=net0,dhcpstart=10.0.2.20` 同时传给 on 的 QEMU 和 DTB 生成；off 的 DTB 生成和实跑都显式传 `-nic none`，以免 QEMU 虚拟机默认添加 PCI 网卡；普通 `run-aarch64-uefi` 的参数保持现有行为。使用 `ProcessSession(argv, run_dir, 120, writable_stdin=True)` 和 `parse_product_boot_evidence` 等待串口 shell，随后发送 `/bin/aarch64_net_boot_probe <参数>; echo aarch64-net-boot-exit=$?`。在 `wait_for` 的新增片段中等待结束标记，留出短 drain 再停止 QEMU，最终用 `validate_serial(session.text, mode)` 校验完整串口。超时、主动停止前 QEMU 已退出、fatal、缺少唯一 PASS/exit 证据或宿主服务失败均返回非零。两轮均保存 DTB、argv、QEMU 日志和宿主收发记录，所有出口清理 QEMU、监听 socket、连接和临时磁盘。以任务 1 前的产品内核作负向控制时，有卡验收应缺少 lwIP 证据，普通 shell 已启动也不能通过。
- [ ] **运行测试。** 以下命令完成 on/off 之后，两个模式均通过才提交。复核同一源镜像未写改，验证普通产品 manifest 未纳入探针。

  ```sh
  net_build=$(mktemp -d /tmp/os01-a64-net-build.XXXXXX)
  net_logs=$(mktemp -d /tmp/os01-a64-net-logs.XXXXXX)
  python3 -m unittest qemutests.test_aarch64_network_boot
  make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$net_build" AARCH64_NET_BOOT_TEST=1 aarch64-uefi
  python3 qemutests/aarch64_network_boot.py \
    --qemu "$(command -v qemu-system-aarch64)" \
    --firmware "$net_build/firmware/QEMU_EFI.fd" \
    --image "$net_build/image/aarch64-uefi.img" --log-dir "$net_logs"
  ```
- [ ] **提交** `test(aarch64): verify MMIO network boot and socket fd ABI`。

## 任务 4：回归后更新项目文档

**文件** 修改 `docs/arch.md`、`docs/roadmap.md`。

- [ ] **跑回归。** 执行下列命令并保留完整输出。任务 1 的 M4 与任务 3 的 on/off 结果也进入同一验收记录。

  ```sh
  make PROFILE=x86_64-clang test-host
  make PROFILE=x86_64-clang test-static
  make PROFILE=aarch64-clang test-aarch64-audit
  make PROFILE=x86_64-clang test-qemu SUITE=network
  ```

  宿主/静态审计零失败，aarch64 栈帧上限 512 字节，x86 网络套件 11 项通过。若网卡注册、在线或 socket 探针失败，沿串口标记最后到达的位置调查真实启动路径。在线之后的收发失败，结合 DHCP 地址、宿主请求/应答和驱动 IRQ 模式定位。修复任务 2 所需的问题并重跑对应失败用例；保留 IRQ/轮询的独立归因在任务 3。
- [ ] **同步当前状态。** 更新 `docs/arch.md` 能力表和 aarch64 网络缺口，写入产品 1、自测 0、单核 QEMU 按需开启网卡和 native 13 项。实际验收通过后才在 `docs/roadmap.md` 标记任务 2 完成并记录交接，任务 3 保留完整 E2E、入站转发、IRQ/轮询取证及双核阻塞路径。
- [ ] **提交** `docs(aarch64): record network boot and socket ABI coverage`。
