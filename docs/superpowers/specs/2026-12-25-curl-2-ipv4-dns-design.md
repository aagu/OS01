# CURL-2 同步 IPv4 解析验收设计

## 目标

[路线图 CURL-2](../../roadmap.md#curl-移植) 要求在 x86_64-clang 和 aarch64-clang 的 QEMU 来宾里，用受控 DNS 服务验证 libc 的同步 IPv4 解析。两端各完成一次独立验收，供 CURL-3 的域名下载使用。范围限于现有 UDP、IPv4 和 `getaddrinfo()`。curl 配方、HTTP、TLS、异步解析、DNS 配置以及通用 DNS 协议扩展属于其他工作。

## 方案选择

现有 `user/nettest.c` 查 `localhost`，依赖 SLIRP 转发到宿主解析器，无法规定 NXDOMAIN 或丢包。改用测试专用 libc 地址或端口可以简化服务，但会改变实际解析路径。选择在 QEMU 的隔离以太网上模拟 DHCP 和 DNS，保留 `libc/network/getaddrinfo.c` 的固定目标 `10.0.2.3:53`、单次 UDP 查询和 5000 ms 等待。这样可以同时核对来宾返回值和线上的请求、应答及静默行为。

新增独立的 `user/test_curl_dns.c`，仅在 `OS01_TESTD=1` 时由 `user/apps.mk` 纳入 `USER_FLAT_SOURCES`。沿用 `config/rootfs.mk` 的 `/bin/` 安装规则，静态链接目标 libc。独立程序可隔离测试代码，复用 `user/nettest.c` 的 DHCP 就绪检查思路。

## 来宾契约

每次调用前清空结果指针，使用零初始化的 hints，设 `ai_family=AF_INET`、`ai_socktype=SOCK_STREAM`，协议和标志为 0。直接调用目标 libc 的 `getaddrinfo(node, "80", &hints, &res)`，按下表顺序执行。

| 用例 | node | 来宾断言 | 服务端证据 |
|---|---|---|---|
| literal | `192.0.2.10` | 返回 0，地址为输入值 | 无 DNS 查询 |
| a | `web.os01.test` | 返回 0，地址为 `10.0.2.2` | 一次 IN A 查询，回复单条 A |
| missing | `missing.os01.test` | 返回 `EAI_NONAME`，结果为空 | 一次 IN A 查询，回复 NXDOMAIN |
| silent | `silent.os01.test` | 返回 `EAI_AGAIN`，结果为空，耗时 4500–7000 ms | 一次 IN A 查询，记录并丢弃，无回复 |

成功时检查单个结果、`ai_family`、`ai_socktype`、`ai_addrlen == sizeof(struct sockaddr_in)`、非空地址、`sin_family`、IPv4 字节及网络序端口 80。释放每个非空结果。使用 `clock_gettime(CLOCK_MONOTONIC)` 在调用前后取样，时钟错误或倒退均失败。静默窗口围绕 libc 的 5000 ms 设定，容纳计时粒度与调度延迟。宿主超时只用于终止挂起的运行。

先等待 `SYS_getifaddr` 返回 DHCP 地址 `10.0.2.20`，沿用 40 次、每次 250 ms 的上限。未就绪时直接失败。每个用例输出独立的开始和结果行，结果带返回码、耗时、成功时的地址和端口及 PASS/FAIL。四项均通过才返回 0。错误时打印诊断并返回非零。

## 隔离网络

宿主 Python 服务在启动 QEMU 前监听 `127.0.0.1` 的临时 TCP 端口，使用 `-netdev socket,id=net0,connect=127.0.0.1:<port>`。该连接承载以太网帧，DNS 仍为来宾 UDP。每次运行只连接一个 NIC，x86_64 用 e1000，aarch64 用现代 virtio-net-device。测试网段内的报文只在 QEMU 与服务之间传递，无需特权端口、TAP、宿主 DNS 或外网。

- 按 4 字节大端长度读取完整帧，处理分段与合并，限制帧长。用固定本地管理 MAC 响应 `10.0.2.2` 和 `10.0.2.3` 的 ARP。忽略无关启动流量。
- DHCP 对 DISCOVER 和 REQUEST 分别发 OFFER 和 ACK，匹配事务 ID 与客户端 MAC，提供 `10.0.2.20/24`、网关和服务器 `10.0.2.2`、DNS `10.0.2.3` 及覆盖整次运行的租期。允许重复握手。记录 ACK，来宾还须实际观察到租约地址。
- 验证 IPv4、UDP 长度与 DNS 问题边界，要求来自租约地址、目的 `10.0.2.3:53`、标准查询、一个完整的 IN A 问题。记录名字、事务 ID、源端口和处理动作。未知名字、重复或错误查询使运行失败。
- 从 `10.0.2.3:53` 回到请求源地址和端口，回显事务 ID 与问题。A 响应使用 NOERROR、一个指向问题名的压缩 owner 和 4 字节地址。NXDOMAIN 使用 RCODE 3、零答案。生成有效 IPv4 和 UDP 校验和。静默用例只记录接收，保持链路正常，不发 UDP 或 ICMP 错误。
- 每次运行记录完整查询序列。只接受 `web.os01.test → missing.os01.test → silent.os01.test`，动作依次为成功发送 A、成功发送 NXDOMAIN、丢弃。任一多余查询都失败。服务异常、断链和发送失败须传到 runner。

## 运行与判定

新建双 profile 独立目标 `make PROFILE=<profile> test-curl-dns`，递归构建 `OS01_TESTD=1 IMAGE_SET=base image`，使用 `$(BUILD_DIR)/image/testd/disk.img`。沿用各架构的固件和 QEMU 配置，使用 `MachineProfile` 和 `MachineSession`，单 CPU、512 MiB。aarch64 按 `qemutests/aarch64_network_e2e.py` 的正常 IRQ 路径生成匹配设备的 DTB。DTB 生成使用同一 NIC 与 `-netdev user,id=net0,restrict=on`，实际启动时才连接测试服务，避免生成 DTB 时占用唯一连接。aarch64 的可写固件使用独立副本。

`MachineProfile.plan_text` 在私有镜像中注入以下计划。只以 `@OS01EV v=2` 和宿主网络记录判定，串口用于诊断。

```text
suite=curl-dns
step id=dns timeout=30 req=1 cmd=/bin/test_curl_dns
```

总宿主时限 120 秒。要求 `wait_for_event("end")` 成功，`finish_testchan()` 返回 `ok` 和 `ended`，唯一通过步骤为 `dns`，无失败、跳过、协议错误或输出截断。核对该步骤的完整 stdout，要求 DHCP 成功、四项按序各出现一次且全部通过。缺项、重复、乱序、非零退出、崩溃、服务异常、提前结束或超时均返回非零。

服务持续读取至 QEMU 停止。runner 先检查步骤结果与会话状态，标记主动停机，再停止 QEMU。服务读完已排队的帧至 EOF，只有主动停机后的帧边界 EOF 属于正常结束。连接提前关闭、残帧或线程异常均失败。限时回收线程后再核对最终查询序列，禁止提前快照判定。启动失败或超时须关闭监听和连接以解除阻塞。

按[测试规范 §9.2](../../testing/testing-policy.md#92-六条测试编写准则) 使用 `RunArchive` 和 schema v2 `RunReport`，保留命令、服务记录、失败原因及原始 `serial.log`、`testchan.log`。崩溃或超时在停机前调用 `capture_failure()` 保存 `forensics.json`。在 `qemutests/suites.py` 登记两个 profile 的独立 suite，指向同一目标。宿主测试声明 `TEST_MANIFEST`，在 `config/test-scenarios.json` 登记 E2E 场景及 harness 覆盖，执行 `make regen-test-catalog` 和 `make check-scenarios`。

宿主测试覆盖帧分段、DHCP、ARP、DNS 应答、丢弃、异常以及事件流和服务证据的联合判定。双架构均须实跑通过。实现者可自行选择内部函数划分及日志编码。
