# ospkg 软件包管理

`ospkg` 随 [base 镜像](../build/build.md#镜像集合image_set)安装。客户端源码位于 [user/ospkg](../../user/ospkg/)，仓库配置位于客体的 `/etc/ospkg/repo.conf`。

## 在系统中管理软件包

先配置可访问的仓库，再在 OS01 命令行中运行以下命令。以安装 TinyCC 为例。

```sh
ospkg update
ospkg list
ospkg install tinycc
ospkg files tinycc
ospkg verify
```

| 操作 | 命令 |
| --- | --- |
| 查询文件归属 | `ospkg owner <路径>` |
| 升级指定包或全部已安装包 | `ospkg upgrade [包名]` |
| 回滚到上一份快照 | `ospkg rollback <包名>` |
| 卸载并保留配置 | `ospkg remove <包名>` |
| 卸载并清除配置 | `ospkg purge <包名>` |
| 清理不再需要的自动依赖 | `ospkg autoremove` |
| 恢复未完成的事务 | `ospkg recover` |
| 校准系统时钟 | `ospkg sync-time` |

无电池 RTC 设备在 `update`/`install`/`upgrade` 遇到 HTTPS 仓库且系统时间早于 2025-01-01 时，会自动通过 SNTP/HTTP `Date` 校准时间；可用 `--no-time-sync` 或 `OSPKG_NO_TIME_SYNC=1` 关闭，用 `--ntp-server <host[:port]>` 指定服务器。

### 常用全局选项

| 选项 | 说明 |
| --- | --- |
| `--dry-run` | 预览变更；存在未缓存或过期缓存时自动降级为索引级预览 |
| `--root <dir>` | 对指定根目录离线操作（自举/镜像维护） |
| `--dev-repo <url>` | 非持久化未签名开发仓模式（不写签名状态，同 version/revision 可按 `sha256` 差异重装） |
| `--timeout <sec>` / `--retries <n>` | 下载超时与重试次数（也可用 `OSPKG_FETCH_TIMEOUT` / `OSPKG_FETCH_RETRIES`；仅对瞬态网络错误与 429/5xx 重试） |

### 包更名与自升级

包更名通过配方中的可选 `replaces` 声明，`upgrade` 时自动完成旧包退役与文件所有权移交。运行 M2 之前版本（如 `ospkg 0.2.0`）的设备升级 `ospkg` 前，先按[旧版 `ospkg` 一次性 Bootstrap 自升级指南](../pkg/bootstrap-upgrade.md)受管引导一次。

## 进度提示

交互终端下，`ospkg update`、`install`、`upgrade`、`remove`、`rollback`、`recover`、`sync-time` 等耗时命令会在标准错误输出单行动态进度条。标准错误不是 TTY 时进度自动关闭；自动化脚本或 E2E 可用 `-q` / `--quiet` 显式关闭，保持原有的非进度输出。

## 构建与制镜

[软件包锁](../../config/packages.lock)列出包及目标。[原生配方](../../config/packages/)定义文件、依赖与启动项，第三方配方由 [os01-packages](https://github.com/aagu/os01-packages) 提供。源码构建和缓存配置见[构建指南](../build/build.md#第三方软件包)。

`IMAGE_SET` 选择一组根包。制镜器按依赖关系展开包集合，并校验各包随身携带的 `/etc/inittab.d/*.conf` drop-in 启动项；系统启动时由 `/bin/init` 按字典序加载 `/etc/inittab.d/`（若存在显式 `/etc/inittab` 则作为覆盖层最后加载）。默认镜像位于 `build/<profile>/image/disk.img`，其他集合位于 `build/<profile>/image/sets/<set>/disk.img`。

## 仓库与发布

v2 使用 `PKGINFO`、`MANIFEST`、`INDEX.v2`、`release.json` 和 `objects/sha256`。目标按架构、平台和 ABI 区分。客户端更新签名仓库时校验签名、快照序号和摘要。

[发布工作流](../../.github/workflows/packages.yml)负责生成 testing 快照、制镜、客体验收和 stable 晋级。格式和事务细节见 [v2 设计](../superpowers/specs/2026-12-19-ospkg-v2-design.md)。
