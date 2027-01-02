# 旧版 `ospkg` 一次性 Bootstrap 自升级指南（OSPKG-10）

运行 M2 之前版本（例如 `ospkg 0.2.0`）的设备将 `ospkg` 自身标记为 `protected` 且禁止对 `protected` 包执行 `upgrade`，因此在真机上运行 `ospkg upgrade ospkg` 会被旧客户端拒绝。

自 M2（`OSPKG-7`）起，新版 `ospkg` 已放开对 `protected` 包的在线原子 `upgrade` 与 `rollback`。存量旧设备只需执行一次受管 bootstrap 升级，即可永久解除自升级死锁。

## 方式 A：通过宿主机局域网 `dev_proxy`（推荐，适合真机调试）

1. 在宿主机构建目标架构的新版 `ospkg` 并启动 overlay proxy：
   ```bash
   # 例：Orange Pi 6 Plus / aarch64
   make PROFILE=aarch64-clang dev-pkg PKG=ospkg
   make PROFILE=aarch64-clang dev-proxy
   ```
2. 在目标机拉取新版静态 PIE 二进制并核对 SHA-256：
   ```sh
   curl -fsSL http://<HOST_IP>:8080/bootstrap/ospkg -o /tmp/ospkg.new
   curl -fsSL http://<HOST_IP>:8080/bootstrap/ospkg.sha256
   sha256sum /tmp/ospkg.new
   chmod 0755 /tmp/ospkg.new
   ```
3. 使用新版客户端通过**受管事务**完成自升级（切勿直接 `cp` 覆盖 `/bin/ospkg`，否则会破坏 `installed.db` 与 `ospkg verify`）：
   ```sh
   /tmp/ospkg.new update
   /tmp/ospkg.new upgrade ospkg
   rm -f /tmp/ospkg.new
   ospkg verify
   ```

## 方式 B：从已发布仓库归档提取（无宿主机直连时）

1. 从当前 `stable` / `testing` 频道下载 `ospkg` 的 `.ospkg` 归档（或由其他主机解压出其中的 `bin/ospkg` 并校验归档与二进制 SHA-256），传至目标机 `/tmp/ospkg.new`。
2. `chmod 0755 /tmp/ospkg.new` 后执行与方式 A 第 3 步相同的受管升级命令：
   ```sh
   /tmp/ospkg.new update
   /tmp/ospkg.new upgrade ospkg
   rm -f /tmp/ospkg.new
   ospkg verify
   ```

## 后续迁移

完成 `ospkg` 自升级后，即可继续使用新版 `ospkg` 正常执行：
```sh
ospkg --dry-run upgrade
ospkg upgrade
```
