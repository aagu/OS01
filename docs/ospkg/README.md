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

## 进度提示

交互终端下，`ospkg update`、`install`、`upgrade`、`remove`、`rollback`、`recover`、`sync-time` 等耗时命令会在标准错误输出单行动态进度条。标准错误不是 TTY 时进度自动关闭；自动化脚本或 E2E 可用 `-q` / `--quiet` 显式关闭，保持原有的非进度输出。

## 构建与制镜

[软件包锁](../../config/packages.lock)列出包及目标。[原生配方](../../config/packages/)定义文件、依赖与启动项，第三方配方由 [os01-packages](https://github.com/aagu/os01-packages) 提供。源码构建和缓存配置见[构建指南](../build/build.md#第三方软件包)。

`IMAGE_SET` 选择一组根包。制镜器按依赖关系展开包集合，并校验各包随身携带的 `/etc/inittab.d/*.conf` drop-in 启动项；系统启动时由 `/bin/init` 按字典序加载 `/etc/inittab.d/`（若存在显式 `/etc/inittab` 则作为覆盖层最后加载）。默认镜像位于 `build/<profile>/image/disk.img`，其他集合位于 `build/<profile>/image/sets/<set>/disk.img`。

## 仓库与发布

v2 使用 `PKGINFO`、`MANIFEST`、`INDEX.v2`、`release.json` 和 `objects/sha256`。目标按架构、平台和 ABI 区分。客户端更新签名仓库时校验签名、快照序号和摘要。

[发布工作流](../../.github/workflows/packages.yml)负责生成 testing 快照、制镜、客体验收和 stable 晋级。格式和事务细节见 [v2 设计](../superpowers/specs/2026-12-19-ospkg-v2-design.md)。
