# TEST-2 测试套件合并：交接文档（Handoff）

- **日期**：2026-12-20（第十一版，切入 Phase 3 QEMU runner 迁移首批后更新）
- **Worktree**：`/home/aagu/OS01/.worktrees/test-2-consolidation`
- **分支**：`feat/test-2-consolidation`（**2026-12-20 已 rebase 到 `origin/master` `2e8bb75c`**：200 个补丁提交 + 接手修复，再叠加 `9973e230` master 新增测试移植、`42da502d` 暂存评审修复 cherry-pick、`5e908195` 子集选择 rulefile 顺序修复与本文档提交，工作区干净；累计较 `origin/master` 新增 202 个提交）
- **谱系说明**：§2/§4 台账里部分批次哈希指向作者侧被重写前的历史，在本分支不存在；对应提交以主题为准（`git log --oneline origin/master..HEAD`），inc4 起与本分支内容一致但哈希不同。
- **Plan**：`docs/superpowers/plans/2026-12-19-test-suite-consolidation-implementation-plan.md`
- **进度报告**：`docs/superpowers/reports/2026-12-19-test-suite-consolidation-progress.md`（§4 含逐批台账，为最新事实来源）
- **状态**：**目标未全部达成，不得标记 GOAL_COMPLETE。**

## 1. 当前指标 vs. Plan 终态目标

| 指标 | 基线 | 当前 | Plan 终态目标 | 状态 |
| --- | ---: | ---: | --- | --- |
| `TEST_MANIFEST` 套件数 | 47 | **25** | 20–25 | 已达成 |
| 退役编译期故障宏（Denylist） | 0 | **37**（+`ARCH6_FSSTRESS_TEST`；扫描范围扩至 `config/*.mk`） | 全部单故障宏清零 | 基本达成（余 2 个显式例外，见 §3.1） |
| `console-scrape-legacy` 豁免 | 3 | **0** | 0 | 已达成（但见 §3.2 的 v2 会话栈审计） |
| `config/test-bridge.json` | 226 条 | 已删除 | 删除 | 已达成 |
| `config/test-catalog.json` 总条目 | 824 | **642** | — | — |
| `host` 目录条目 | 374 | **211**（222 → 211，本批新增 11 簇 22→11 源文件） | 80–120 个二进制 | 未达成（持续聚合中） |
| `TEST_BINS`（默认构建） | 301 | **209**（207 `TEST_BINS` + 2 `--exit-status`，全量 `test-host` 209/209 PASS） | — | — |
| `hosttests/mk/*.mk` 行数 | 11,650 | **8,836**（177 条规则已 `link:` 元数据化） | `< 1,500` | 未达成（与聚合强耦合） |
| 场景数 / `distinct_risk` 缺失 | 515 / >0 | **495 / 0** | 缺失 0 | 已达成 |
| 生产内核 `ktest_fault_active` 活跃调用点 | — | **0 / 0** | 0 / 0 | 已达成 |

## 2. 交接后的已完成工作（全部已提交、门禁全绿）

### 接手会话（主批）
- **`a5918642`**：`make test-harness` 接手验证 89/90——唯一红灯 `test_aarch64_ap_boot_contract` 是陈旧引用（差分探针仍编译已退役宏 `AARCH64_SMP_TEST_NO_ACK_CPU`）；改为「生产旗标 vs `-DOS01_SELFTEST=1`」差分 + `ktest_fault_active` 调用边断言。
- **`8ff41f09`**：**`ARCH6_FSSTRESS_TEST` 退役**——套件并入 `OS01_USERSPACE_TEST=1` testd 镜像，`arch6_fsstress.py` 重写为 `MachineSession` + OS01EV v2；`config/inittab.arch6-fsstress` 删除；CI 入口改 `env QEMU_SMP=4 make SMP=4 test-qemu SUITE=arch6-fsstress`；实机 QEMU 12/12 worker + final PASS。顺带修复 `run_test.py` `TestRunner` 缺 `firmware` 属性（MachineSession 系 runner 经 run_test.py 分发必挂）。
- **`5737c7aa`**：**FB_RESOLUTION_TEST 交叉层解耦**——`uapi/fb_test.h` 无条件进 sysroot、`mk/components/sysroot.mk` 缓存键去 flavor；`tools/tests/test_kernel_headers.py` 改钉无条件发布契约。`CAPACITY_TEST`/`FB_RESOLUTION_TEST` 作为**显式例外**记录理由进 testing-policy（fd 表静态尺寸 / 运行期按 PID 布防不可用启动期 failpoint 表达）。
- **`dd09e781`**：**link: 元数据化 167 条**手写规则 + `scan_tests.py` 新增 host-only `framework: none` 字段。
- **`23976ac4`**：changelog / roadmap / 进度报告收尾。

### 续做批次
- **`c92e96dd`**：link: 转换收口，累计 **177 条**（转换器三扩展：带引号 `-D` 保留、单依赖 `$<` 归一、同 tid 多 elf 规则取带配方的一条）；**8 对结构性手写**（源文件名≠二进制 id 的多源编译、wm 链接序敏感）——勿再尝试机械转换。
- **`52017c18`**：**§3.2 runner 会话栈审计表**（进度报告 §4.4）——6 套件入口 runner 已上 MachineSession（arch10-capacity、arch6-fsstress、kernel-selftest、wm-all/wm、terminal-wm、gui-desktop + af_unix/ospkg/el0/pcie），**约 20 个 runner 模块仍是 ProcessSession 串口协议解析**，逐 runner 清单在该表。
- **`39594d70`**：聚合簇 1——`test_mm_header_suite`（2→1，11 cases；节顺序即契约：vmm 头隔离检查先于私有头 include）。
- **`f3c8379b`**：聚合簇 2——`test_poll_suite`（5→2，47 cases；mock 参数化 mode-flag 模式：`g_kmalloc_mode/g_wq_mode/g_sched_mode/g_vfs_read_mode/g_copy_*_fail`；断言 315 处逐类一致；`nofile64/test_poll_nofile64.elf` 保留为 `-DOS01_NOFILE_CAPACITY=64` 第二构建；`build_contract.sh` 契约分支随改名）。
- **`baaf0cc2`**：聚合簇 3——`test_gicv3_suite`（3→1，26 cases；fatal 钩子 armed-longjmp 统一；**强-强冲突**以 `-Dgicv3_lpi_dispatch=g3i_impl_lpi_dispatch` 等三个 `-D` 编译生产源 flavor 解决）。
- **`47f218f4`**：聚合簇 4——`test_xhci_ext_suite`（7→1，33 cases；两世界结构：RP1/Q8B mock 前端 vs DMA/HID 真实 `xhci_production.o`，九个驱动函数 `-D` flavor 共存；`test-host.mk` 两处悬空目标随改名修复）。
- **实机回归闭环（全部 exit 0）**：`test-syscall` 183/183、`KERNEL_SELFTEST=1 test-kernel-selftest`、`phase-0`、`arch6-fsstress` 12/12、`resolution-fault`（`FB_RESOLUTION_TEST=1` 变体镜像 + QEMU 显示路径）。
- 文档批次：`9068eb7d`、`532a797a`、`7d2cd713`、`fc8e0b7e`、`eca81139`、`d9ba1f0e`。

### 续做批次（第六批，基于 `4a175e0`）
- **`7afdb07`**：聚合簇 5——`test_terminal_suite`（4→1，85 cases，951/951 static asserts，`--shuffle=42/7/1337` PASS）。
- **`e72cd5c`**：聚合簇 6——`test_wm_suite`（3→1，14 cases，325/325 static asserts，`--shuffle=42/7/1337` PASS）。
- **`90112ef`**：聚合簇 7——`test_desktop_suite`（3→1，38 cases，417/417 static asserts，`--shuffle=42/7/1337` PASS）。
- **`e0cde1c`**：聚合簇 8——`test_gui_input_suite`（4→1，67 cases，564/564 static asserts，`--shuffle=42/7/1337` PASS）。
- **`7edb0a1`**：聚合簇 9——`test_gui_integration_suite`（3→1，25 cases，360/360 static asserts，合入 `gui_theme`/`gui_theme_apply`，`--shuffle=42/7/1337` PASS）。
- **`7d04411`**：聚合簇 10——`test_libc_parse_suite`（3→1，25 cases，255/255 static asserts，`--shuffle=42/7/1337` PASS）。
- **`21be175`**：聚合簇 11——`test_libc_stream_suite`（3→1，34 cases，262/262 static asserts，`--shuffle=42/7/1337` PASS；`libc/stdio/stdio_file.c` 新增 `OS01_HOST_TEST` 专用 `__os01_stdio_reset_stdin_for_test()`）。
- **`bf80e7e`**：修复早期聚合/转换遗留的 7 处悬空 `LINK_GROUP_*`（`cpu-time-suite`/`udm-suite`/`sdhci-suite`/`serial-suite`/`fs-ipc-suite`/`user-vm-stack-suite`/`itimer-suite`）及 `test_libc_api` 缺失 `$(LIBC_API_MANIFEST)` 与 `$(LIBC_API_PROBE_DIR)` 目录依赖；全量 `test-host` **275/275 PASS**。

### 续做批次（第七批，基于 `1b977cf`）
- **`e5a89ae`**：聚合簇 12——`test_monitor_user_suite`（3→1，55 cases，649/649 static asserts，`--shuffle=42/7/1337` PASS）。
- **`bb4dc35`**：聚合簇 13——`test_accounting_suite`（2→1，19 cases，157/157 static asserts，`--shuffle=42/7/1337` PASS）。
- **`e9ff822`**：聚合簇 14——`test_sched_notify_suite`（3→1，13 cases，83/83 static asserts，`--shuffle=42/7/1337` PASS）。
- **`78147d0`**：聚合簇 15——`test_early_arena_suite`（3→1，33 cases，108/108 static asserts，`--shuffle=42/7/1337` PASS；`early_arena.c` 新增 `OS01_HOST_TEST` 专用复位钩子）。
- **`666bfec`**：聚合簇 16——`test_fb_state_suite`（3→1，44 cases，139/139 新增 static asserts，`--shuffle=42/7/1337` PASS；`fb_state.c` 新增 `OS01_HOST_TEST` 专用复位钩子）。
- **`0475145`**：聚合簇 17——`test_doom_input_suite`（2→1，7 cases，57/57 static asserts，`--shuffle=42/7/1337` PASS）。
- **`a540c75`**：聚合簇 18——`test_brk_suite`（2→1，27 cases，203/203 static asserts，`--shuffle=42/7/1337` PASS）。
- **`e977a1c`**：聚合簇 19——`test_rp1_mip_suite`（3→1，12 cases，293/293 static asserts，`--shuffle=42/7/1337` PASS；`rp1_pcie.c` 新增 `OS01_HOST_TEST` 专用复位钩子）。全量 `test-host` **262/262 PASS**。

### 续做批次（第八批，基于 `72498ba`）
- **`b59946d`**：聚合簇 20——`test_tlb_protocol_suite`（2→1，12 cases，53/53 static asserts，`--shuffle=42/7/1337` PASS）。
- **`31f264c`**：聚合簇 21——`test_conc_suite`（3→1，10 cases，14/14 static asserts，`--shuffle=42/7/1337` PASS）。
- **`3a0e13e`**：聚合簇 22——`test_arena_suite`（2→1，21 cases，58/58 static asserts，合入 `test_aarch64_device_window`，`--shuffle=42/7/1337` PASS）。
- **`3488339`**：聚合簇 23——`test_boot_services_suite`（4→1，13 cases，109/109 static asserts，`--shuffle=42/7/1337` PASS）。
- **`f776b73`**：聚合簇 24——`test_doom_runtime_suite`（2→1，15 cases，80/80 static asserts，`--shuffle=42/7/1337` PASS）。
- **`b9c24f0`**：聚合簇 25——`test_boot_irq_rtc_suite`（2→1，13 cases，90/90 static asserts，`boot_irq_time/runtime.c` 新增 `boot2_pending_reset()`，`--shuffle=42/7/1337` PASS）。
- **`af9fb29`**：聚合簇 26——`test_page_table_a64_suite`（2→1，3 cases，21/21 static asserts，`--shuffle=42/7/1337` PASS）。
- **`835657a`**：聚合簇 27——`test_page_table_contract_suite`（2→1，16 cases，72/72 static asserts，`--shuffle=42/7/1337` PASS）。
- **`e5064f9`**：聚合簇 28——`test_procfs_suite`（2→1，19 cases，284/284 static asserts，`thermal.c` 新增 `OS01_HOST_TEST` 专用 `thermal_test_reset()`，`--shuffle=42/7/1337` PASS）。全量 `test-host` **251/251 PASS**。

### 续做批次（第九批，基于 `40998ed`）
- **`3d1531d`**：聚合簇 29——`test_aarch64_pt_suite`（2→1，42 cases，399/399 static asserts，1500/1500 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`3b211e6`**：聚合簇 30——`test_boot_subsys_contract_suite`（3→1，34 cases，272/272 static asserts，369/369 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`849e23a`**：聚合簇 31——`test_xhci_suite`（2→1，56 cases，669/669 static asserts，1940/1940 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`baf3e81`**：聚合簇 32——`test_virtio_pci_net_suite`（2→1，22 cases，269/269 static asserts，349/349 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`aac02eb`**：聚合簇 33——`test_kqueue_poll_suite`（2→1，16 cases，122/122 static asserts，376/376 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`c384641`**：聚合簇 34——`test_aarch64_mmio_map_suite`（2→1，21 fork 隔离用例，262/262 去重后静态断言，`--shuffle=42/7/1337` PASS）。
- **`9ca95a8`**：聚合簇 35——`test_itimer_dispatch_suite`（3→1，3 cases，72 static asserts，134/134 runtime asserts，`--shuffle=42/7/1337` PASS）。
- **`d683f6e`**：修复 `hosttests/mk/monitor.mk` 中 `MONITOR_COLLECT_CFLAGS` 与 `MONITOR_MAIN_CFLAGS` 对调的 `-Dread` 宏（干净重建 `test-host` 检出）；全量 `test-host` **242/242 PASS**（exit 0）。

### 续做批次（第十批，基于 `bac6e8c`）
- **`6da57db`**：聚合簇 36——`test_libc_stdio_suite`（3→1，34 cases，145/145 static asserts，修复 `test_fclose_releases_slot_for_reuse` 乱序下依赖 glibc tcache 的伪断言，`--shuffle=42/7/1337` PASS）。
- **`9410ff5`**：聚合簇 37——`test_libc_stream_suite`（2→1，48 cases，441 static asserts，`fork()` 隔离破坏性关闭标准流检查并恢复 fd 0，`--shuffle=42/7/1337` PASS）。
- **`07c1cdd`**：聚合簇 38——`test_fb_state_suite`（2→1，45 cases，541/541 static asserts，合入 `test_fb_uapi`，`--shuffle=42/7/1337` PASS）。
- **`4f04c1c`**：聚合簇 39——`test_aarch64_pt_suite`（2→1，43 cases，408/408 static asserts，合入 `test_aarch64_user_asid`，`--shuffle=42/7/1337` PASS）。
- **`54ecc6d`**：聚合簇 40——`test_intr_standalone_suite`（2→1，21 cases，56/56 static asserts，合入 `test_aarch64_sync_fault`，`--shuffle=42/7/1337` PASS）。
- **`b247da0`**：聚合簇 41——`test_early_arena_suite`（3→1，63 cases，合入 `test_page_table_layout` 与 `test_page_table_tree`，`--shuffle=42/7/1337` PASS）。
- **`f048840`**：聚合簇 42——`test_blocker_signal_suite`（2→1，26 cases，191/191 static asserts，`-Wl,--wrap=task_wake` 切换模拟/真实唤醒，`--shuffle=42/7/1337` PASS）。
- **`383f2c0`**：聚合簇 43——`test_ext2_bcache_suite`（2→1，14 cases，249/249 static asserts，合并 `ext2_bcache_chain` 与 `ext2_crash_consistency`，`--shuffle=42/7/1337` PASS）。
- **`6424d7a`**：聚合簇 44——`test_vmm_gate_suite`（2→1，3 cases，48 static asserts，`fork()` 隔离单向锁存状态机序列，`--shuffle=42/7/1337` PASS）。全量 `test-host` **231/231 PASS**（exit 0）。

### 续做批次（第十一批，基于 `f6f1817`）
- **`8b83301`**：聚合簇 45——`test_vmm_gate_suite`（2→1，合入 `test_vmm_gate_migration`，扩展 `mock_percpu_data` 至 66 槽位 + `fork()` 隔离，tier `nightly→pr`，88 static asserts，`--shuffle=42/7/1337` PASS）。
- **`7ae8331`**：聚合簇 46——`test_framework_suite`（2→1，19 cases，119/119 static asserts，合入 `test_mock_core`，`--shuffle=42/7/1337` PASS）。
- **`44aec55`**：聚合簇 47——`test_fs_basic_suite`（2→1，23 cases，63/63 static asserts，合入 `test_canon`，`--shuffle=42/7/1337` PASS）。
- **`2bc80c5`**：聚合簇 48——`test_fan_suite`（2→1，12 cases，144 static asserts，合入 `test_fand_curve`，`--shuffle=42/7/1337` PASS）。
- **`e985601`**：聚合簇 49——`test_slab_reservation_suite`（2→1，7 cases，30 static asserts，合入 `test_slab_layout_compute`，`--shuffle=42/7/1337` PASS）。
- **`042b38b`**：聚合簇 50——`test_smp_boot_sync_suite`（2→1，10 cases，33/33 static asserts，合并 `boot_cpu_lifecycle` + `x86_smp_boot_sync`，`framework: none`，`--shuffle=42/7/1337` PASS）。
- **`952ca6f`**：聚合簇 51——`test_sync_primitives_suite`（2→1，12 cases，53 static asserts，合并 `sync_primitives` + `mutex_handshake`，`-pthread -Wl,--wrap=wait_queue_*`，`--shuffle=42/7/1337` PASS）。
- **`3769002`**：聚合簇 52——`test_net_lwip_suite`（2→1，17 cases，171/171 static asserts，合入 `test_lwip_rand`，`--shuffle=42/7/1337` PASS）。
- **`5d15244`**：聚合簇 53——`test_user_memory_helpers_suite`（2→1，6 cases，142 static asserts，合并 `user_stack_writer` + `user_resident`，`--shuffle=42/7/1337` PASS）。
- **`f68c3de`**：聚合簇 54——`test_libc_env_shutdown_suite`（2→1，12 cases，109 static asserts，合并 `libc_environ` + `libc_shutdown`，`sys_reset()` 增加 `errno = 0;`，`--shuffle=42/7/1337` PASS）。
- **`df3be9f`**：聚合簇 55——`test_fs_memfd_append_suite`（2→1，17 cases，181 static asserts，合入 `test_fat32_atomic_rename`，`--shuffle=42/7/1337` PASS）。全量 `test-host` **220/220 PASS**（exit 0）。

### 续做批次（第十二批，基于 `6e5e103`）
- **`b1fd6ba`**：聚合簇 56——`test_procfs_suite`（2→1，23 cases，319/319 static asserts，合入 `test_lsblk`，`--shuffle=42/7/1337` PASS）。
- **`03d6b6c`**：聚合簇 57——`test_sched_wait_futex_suite`（2→1，14 cases，54/54 static asserts，合入 `test_init_backoff`，`--shuffle=42/7/1337` PASS）。
- **`bbc47ae`**：聚合簇 58——`test_aarch64_ipi_suite`（2→1，19 cases，92/92 static asserts，合入 `test_aarch64_resched_sgi`，`--shuffle=42/7/1337` PASS）。
- **`c6d9d96`**：聚合簇 59——`test_aarch64_ipi_suite`（2→1，21 cases，96/96 static asserts，合入 `test_gic_probe`，`--shuffle=42/7/1337` PASS）。
- **`bd880a5`**：聚合簇 60——`test_doom_runtime_suite`（2→1，20 cases，136/136 static asserts，合入 `test_doom_video`，`g_video_mode` 分发，`--shuffle=42/7/1337` PASS）。
- **`375fbee`**：聚合簇 61——`test_file_lifecycle_suite`（2→1，15 cases，133/133 去重后 static asserts，合并 `gfx_file_lifecycle` + `monitor_file`，`--shuffle=42/7/1337` PASS）。
- **`8c00514`**：聚合簇 62——`test_intr_x86_suite`（2→1，8 cases，113/113 static asserts，合并 `intr_irq_x86` + `intr_decode_x86`，`framework: none`，`--shuffle=42/7/1337` PASS）。
- **`a97df82`**：聚合簇 63——`test_intr_aarch64_suite`（2→1，11 cases，163/163 static asserts，合并 `intr_backend_aarch64` + `intr_decode_aarch64`，`framework: none`，`--shuffle=42/7/1337` PASS）。
- **`fd6555a`**：聚合簇 64——`test_pmm_reservation_suite`（2→1，26 cases，186/186 static asserts，合入 `test_monitor_pmm`，`-Wl,--wrap=pmm_arch_boot_reservations` + `g_mon_pmm_init_mode`，`--shuffle=42/7/1337` PASS）。
- **`c4287ac`**：聚合簇 65——`test_aarch64_ipi_suite`（2→1，32 cases，238/238 static asserts，合入 `test_gic_driver`，统一 `gic_driver_mmio_trace.o` 并删冗余 `resched_gic_driver_production.o`，`--shuffle=42/7/1337` PASS）。
- **`b866923`**：聚合簇 66——`test_cpumask_suite`（2→1，12 cases，110/110 static asserts，合并 `cpumask` + `sched_cpumask`，`--shuffle=42/7/1337` PASS）。全量 `test-host` **209/209 PASS**（exit 0）。

### 续做批次（Phase 3 第一批，基于 `74343b6`）
- **`ee319ef`**：`MachineSession` / `MachineProfile` 增强——补齐 `gic_version`、`returncode`/`stopped_by_runner`/`timed_out` 与 `read_serial()`/`text`/`wait_serial()`/`observe_serial()`（21/21 单测 PASS）。
- **`b3ebec9`**：迁移 `qemutests/pci_msi_e2e.py` 至 `MachineSession` 并同步 `msi_selftest.c` 标记；**实机 QEMU (`x86_64`) PASS**。
- **`b48c6d1`**：迁移 `qemutests/exception_trace.py` 至 `MachineSession` 并更新 `test_exception_trace.py`（4/4 PASS）；**实机 QEMU (`trace-read`/`trace-bad-fp`) PASS**。
- **`e7974f2`**：迁移 `qemutests/x86_intr_fault.py` 至 `MachineSession`（复用 `session.qmp`），更新 `test_x86_intr_fault.py`（41/41 PASS，含 LLVM 19 `llvm-objdump` 兼容），补充 `probe_print_variant` 至 `_BP_PROBE_FUNCTIONS`；**实机 QEMU `SUITE=intr-x86` 全部 4 用例（`bp`/`nmi`/`trace-read`/`trace-bad-fp`）PASS**。

## 3. 未实施完毕的内容

### 3.1 Phase 2.3：两个显式例外开关（已裁决保留，勿重复尝试退役）
| 开关 | 保留理由（已写入 testing-policy） |
| --- | --- |
| `CAPACITY_TEST` | `OS01_NOFILE_CAPACITY` 静态尺寸 `files_struct.fd[]/fd_reserved[]/fd_flags[]`（`kernel/include/fs/file.h:153-155`），运行期可调需动态 fd 表重构；容量夹具非单故障宏；产品默认 16→64 是 UAPI 可见变更 |
| `FB_RESOLUTION_TEST` | `/dev/fbtest` 为运行期按 PID 一次性布防的 UAPI 控制设备（ioctl 布防/terminal 消费），启动期内核 failpoint 无法表达；与保留的 `DRIVER_MODEL_FAULT` 同构。交叉层耦合已解除（`5737c7aa`） |

### 3.2 Phase 3 Task 3.1：剩余 27 个 ProcessSession QEMU runner 迁移（当前主线，已完成 3 个）
- 已完成并实机 QEMU 验证：`pci_msi_e2e.py`、`exception_trace.py`、`x86_intr_fault.py`（Phase 3 第一批，详见进度报告 §4.16）。
- 未迁移（27 个）：aarch64 系（`aarch64_uefi_smp`/`aarch64_sched_tick`/`aarch64_ap_scheduler`/`aarch64_scheduler`/`aarch64_user_runtime`/`aarch64_gic_spi`/`aarch64_sync_fault`/`aarch64_serror`/`aarch64_boot_logo`/`aarch64_m1_matrix`/`aarch64_m3_probe`/`aarch64_usb_boot`/`aarch64_network_boot`/`aarch64_network_e2e`）、x86 boot 家族 5 个（`boot_contract`/`boot_failure`/`boot_irq_time`/`boot_lifecycle`/`boot_services`）、`driver_matrix_run`、`usb_boot`/`usb_hid`、`gui_test`、`monitor_test`、`terminal_present_test`、`doom_test`、`run_test.py` 内联旧路径（phase-0/systest/network/inittab-phase/dynamic-smp-product/gfx）。
- 迁移模式参照 `arch6_fsstress.py`（本批重写）与 `af_unix_e2e.py`：`MachineSession` + plan_text 注入 + `wait_for_event("end")` + `finish_testchan()` + `get_step_output()`。
- **每迁一个 runner 实机 QEMU 验证**（本机 x86_64/aarch64 QEMU 11.1.4 均可用——旧 handoff「本机无 qemu-system-*」不成立）。

### 3.3 Phase 3 Task 3.3：退役旧 runner 绑定 harness 单测
- 前提 = §3.2 迁移完成后旧解析函数删除，才删对应绑定单测并把有效参数拼装断言迁入 `test_machine_session.py`。当前 `make test-harness` 仍 90 模块。

### 3.4 Phase 4 Task 4.5：继续聚合（222 → 80–120）+ `.mk` 瘦身（8,888 → `< 1,500`）
- **已验证的聚合流水线**（每簇一个子代理，模板提交 `f3c8379b`/`baaf0cc2`/`47f218f4`）：四条筛选（同配置+共享框架+非 exit-status）→ 冲突符号逐个 diff → mode-flag mock 层（`g_*_mode` + setup 重置）→ 强-强冲突用 `-D` 重命名编译生产源 flavor → 场景 `primary.subcase` 重指向 + `distinct_risk` → 五条门禁（regen/check-catalog/check-scenarios/host-case+SHUFFLE/audit-overlap）→ 全量 `test-host`。
- **候选簇**（同配置空 LINK_GROUP，纯逻辑无生产 mock）：boot 三件套（`test_boot_loader_suite`+`test_boot_uefi_aarch64_suite`+`test_usb_hid_report`，前两个是大套件）、itimer 对（`test_itimer_dispatch`+`test_user_resident`）、`test_itimer_dispatch_a64`+`_frozen`、`test_aarch64_pcie_ecam`+`test_aarch64_virtio_mmio_map`、`test_kqueue`+`test_poll_signal_classification`、`test_tlb_serial_protocol`+`test_vmm_ack_wraparound`（有 LINK_GROUP）。
- **大簇**：XHCI 邻域已并完；`test_percpu_layout` 型小簇已枯竭。剩余多为 2-3 件套。
- **结构性手写**（勿再尝试转换）：8 对 link: 规则（见 §4.4）+ exit-status 测试按 plan 保持独立。

### 3.5 Phase 5 Task 5.3：收尾
- 实机回归已闭环：syscall/selftest/phase-0/arch6/resolution-fault（全部 exit 0）。**剩余**：nightly QEMU 矩阵（boot-x86/usb-x86/doom/driver-model/dynamic-smp-all/aarch64 全家）在 CI 侧跑，或本机长跑；`.github/workflows/ci.yml` 与 `config/test-ci-schedule.json` 的预算核对。
- 文档同步：testing-policy/build.md/filesystem.md/roadmap/changelog 已随批次更新；终态收口时再按最终指标刷一遍。

## 4. 已知风险 / 注意事项
1. **门禁速查**（每簇/每批后必跑）：`make regen-test-catalog && make check-test-catalog && make check-scenarios && make audit-test-overlap`；宿主改动后 `make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`（当前 exit 0）；harness 改动后 `make test-harness`（90/90）。
2. **本机资源**：/tmp 是 20G tmpfs——并行 QEMU 矩阵曾打满（ENOSPC）；`make test-harness` 运行时勿并发其他 make/QEMU 任务（曾致 run 中断，与代码无关）。
3. **新套件元数据必须有 `link:` 字段**，否则 scan_tests 不生成规则（`test-host-case` 会报 No rule）；`framework: none` 判定看剥离 `FRAMEWORK_INC` 之前的原始旗标；`LINK_*` 变量必须递归 `=`。
4. **场景重指向**：`primary.subcase` 必须是 catalog 导出的 subcase 名；`distinct_risk` 记录同套件内各组的行为差异。
5. 聚合断言零损失红线：合并前后 assert_* 宏逐类计数必须一致（三个先例均核对）。
6. production ELF 的 `ktest_fault_active` 是**活跃调用点 0**（AArch64 ELF 保留无引用的中立自测运行时定义属预期，勿以 `nm | grep -c` 误报回归）。

## 5. 建议的接手顺序
1. 继续 §3.4 聚合流水线（候选簇：`aarch64-backend-4k`+`aarch64-pt-split`+`aarch64-pt-suite`、`aarch64-pcie-ecam`+`aarch64-virtio-mmio-map`、`kqueue`+`poll-signal-classification`、`i8042-demux`+`mouse-init`、`xhci-phase3`+`xhci-suite`、`fb-resolution-ioctl`+`fb-writers`、`virtio-net-instances`+`virtio-pci-net`、`itimer-dispatch`+`user-resident`），目标 253→80-120；同步推进 `.mk` 瘦身（聚合是主杠杆）。
2. §3.2 runner 迁移按 §4.4 清单从低耦合开始（建议顺序：`exception_trace`/`usb_boot`/`usb_hid` → boot 家族 → aarch64 系），每迁一个实机验证 + 更新豁免。
3. §3.3：随 §3.2 逐批退役旧 harness 单测。
4. §3.5：nightly 矩阵（CI 或本机长跑）+ 终态文档指标刷新 + GOAL_COMPLETE 判定（当前明确未达成）。
