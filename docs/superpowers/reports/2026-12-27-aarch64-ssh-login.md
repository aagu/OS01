# AArch64 SSH 登录 QEMU 验收报告

- **日期**：2026-12-27
- **目标**：验证 P2「aarch64 网络栈接入」剩余项——QEMU 端口转发默认 `127.0.0.1:2222 -> :22` 下的 aarch64 自动化 SSH 登录验收。
- **结论**：**PASS**。`IMAGE_SET=ssh` 的 aarch64 常规镜像在 QEMU `virt` 上通过 hostfwd 2222 完成 root ed25519 公钥 SSH 登录，远程 shell、`uname`（aarch64）、PID 1 与运行时 Dropbear 主机密钥生成全部通过；源镜像 SHA-256 前后一致。

## 入口与实现

```bash
make PROFILE=aarch64-clang test-aarch64-ssh
```

- `mk/components/test-aarch64.mk` 新增独立目标 `test-aarch64-ssh`（默认 `AARCH64_SSH_PORT=2222`）：构建 `IMAGE_SET=ssh` 镜像（`base` + `dropbear`），调用 `qemutests/aarch64_ssh_e2e.py`。
- `qemutests/aarch64_ssh_e2e.py`：
  - 离线检查源镜像：确认 `/bin/dropbear` 存在，且镜像内不含 `/root/.ssh/authorized_keys` 与 `/etc/dropbear/dropbear_ed25519_host_key`；
  - 复制源镜像到私有 `scratch.img`，通过 debugfs 仅注入临时 ed25519 公钥到 `/root/.ssh/authorized_keys`（`0600`），并把临时私钥写入本次运行归档目录；
  - 使用生成的 QEMU 诊断 DTB 启动 aarch64 `virt`（`virtio-net-device` + `user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22`），显式 `hostfwd` 与默认 `run-aarch64-uefi` 参数一致；
  - 通过 OpenSSH 客户端经 `127.0.0.1:2222` 登录 `root`，记录登录重试次数、各步骤 rc/stdout/stderr、串口日志与镜像摘要到 `ssh.json` / `result.json`（schema v2）。
- `qemutests/test_aarch64_ssh.py`：9 项宿主单测覆盖证据校验（失败登录、错误架构、PID 1、运行时主机密钥、内嵌凭据、镜像摘要变化）与 ext2 `authorized_keys` 注入（0600 内容）。
- 辅助文档：`config/test-scenarios.json` 登记场景 `net.ssh.aarch64_login` 与 `test_framework.aarch64_ssh.unit`；`docs/testing/suites.md` 记录独立入口。该入口需要宿主提供 OpenSSH `ssh`/`ssh-keygen`（当前 CI 镜像未内置，故不加入夜间 CI schedule）。

## 实测证据

运行目录：`build/aarch64-clang/logs/tests/aarch64-ssh/20261227T042436Z-8a8277d2b3f14d4ca7eeca90b24f5f5a/`

- `result.json`：`status=PASS`、`suite=aarch64-ssh`、`profile=aarch64-clang`、`runner_exit_code=0`、`duration_s=3.47`
- `ssh.json`：
  - `port=2222`，`attempts=2`（首次连接发生在 Dropbear 监听就绪前，1s 后重试成功）
  - `source_image_precheck`：`dropbear_present=true`、`authorized_keys_present=false`、`host_key_present=false`
  - `login`：`rc=0`，`stdout="SSH_OK\n"`
  - `shell_arch`：`rc=0`，`SSH_SH_OK` / `SSH_SH_SUB_OK`，`uname -a` 输出 `OS01 os01 0.1.0 0.1.0 aarch64`
  - `pid1`：`rc=0`，`/proc/1/status` 为 `Name:\tinit`、`Pid:\t1`
  - `runtime_hostkey`：`rc=0`，`/etc/dropbear/dropbear_ed25519_host_key` 运行时生成，`-rw------- 1 ... 83` bytes，`HOSTKEY_OK`
  - `inittab`：`dropbear_dir:sysinit:/bin/mkdir /etc/dropbear`、`sshd:once:/bin/dropbear -R -F`
  - 源镜像 SHA-256：`4225716367a85d292463ba74e13375b746ec55e88eb7b6cc5a0c774dc01b6831`（运行前后一致）
- 串口 Dropbear 证据：`Generated hostkey /etc/dropbear/dropbear_ed25519_host_key ...`、`Pubkey auth succeeded for 'root' with ssh-ed25519 key ... from 10.0.2.2:<port>`。

## 门禁

| 门禁 | 结果 |
|---|---|
| `python3 -m unittest qemutests.test_aarch64_ssh -v` | PASS（9 tests） |
| `make regen-test-catalog && make check-test-catalog && make check-scenarios` | PASS（599 条目 / 588 场景） |
| `make check-ci-schedule` | PASS |
| `make PROFILE=aarch64-clang test-aarch64-ssh` | PASS（port=2222） |
