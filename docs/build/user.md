# 用户程序与 SDK

## 程序发现与 app.mk

`user/apps.mk` 发现程序，`make user` 编译并发布 ELF。要把程序装入镜像，还需在 `config/packages/` 中声明安装路径，并通过 `config/image-sets/` 选择相应的包。

简单程序直接放在 `user/<程序名>.c`。多文件程序放在
`user/<程序名>/`，添加 `app.mk`，例如：

```make
# user/example/app.mk；源文件路径相对于此目录
APP_SOURCES := main.c parser.c entry.S
APP_CFLAGS := -DENABLE_FEATURE
APP_LDLIBS := -lgfx
```

每个子目录对应一个同名 ELF；只发现一级子目录中的 `app.mk`，
不会把目录中的辅助 `.c` 当作独立程序。`APP_SOURCES` 必须非空，
支持 `.c` 和 `.S`，也可列出目录内更深层的源文件。顶层单文件与
子目录程序重名时立即报错；`busybox` 名称保留给 BusyBox 构建适配器。

可选变量：

| 变量 | 用途 |
|---|---|
| `APP_CFLAGS` | 追加到本程序目录内源文件的编译选项 |
| `APP_LDFLAGS` | 追加到本程序的链接选项 |
| `APP_LDLIBS` | 额外静态库，放在应用对象之后、默认 `-lc` 之前 |
| `APP_SHARED_SOURCES` | 相对于 `user/` 的共享源文件，以全局选项编译一次 |
| `APP_EXTRA_OBJS` | 资源生成规则提供的额外对象 |

共享辅助代码放在 `user/common/`；此目录不放 `app.mk`。
双架构的用户程序均使用 PIE。`user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 列出通过 `/lib/ld.so` 加载共享库的程序。静态 PIE 使用 `libc/arch/<arch>/user-pie.ld`。运行 `make PROFILE=<profile> test-user-pie` 可审计用户态及 BusyBox 的 ELF 头、动态表与重定位。

`make PROFILE=<profile> pkg-sdk` 将目标头文件、`crt0.o`、`libc.a`、`libm.a`、`libc.so`、`libm.so` 和链接配置导出到 `build/<profile>/pkg/sdk/`。第三方可执行程序配方可在确定配方目录后引入 `$(SDK_ROOT)/usr/lib/user-dynamic.mk`。编译采用 `$(ARCH_FLAGS)`，最终链接使用以下规则。

```make
include $(SDK_ROOT)/usr/lib/user-dynamic.mk
$(OUT_DIR)/app.elf: $(APP_OBJS)
	$(CC) --target=$(TARGET) -fuse-ld=lld $(OS01_DYNAMIC_LDFLAGS) $^ -lc -o $@
```

数学函数需要追加 `-lm`。动态 PIE 使用 SYSV hash、立即绑定和绝对路径的 `DT_NEEDED`。BusyBox、Dropbear、dte、SQLite3 和 TinyCC 的运行时依赖均包含 `libc` 包，该包提供解释器及两个共享库。TinyCC 在目标系统内编译程序时使用随包安装的静态归档。

对象与 `.d` 依赖文件保留在 profile/variant 的构建目录内，修改头文件
或 `app.mk` 会触发相应重建。

`app.mk` 同时被顶层发现逻辑与用户组件读取。自定义资源规则及
`APP_EXTRA_OBJS` 应放在 `ifeq ($(USER_BUILD_CONTEXT),1)` 条件内，
使用 `$(OBJ_DIR)` 存放生成文件；可参考 `user/terminal/app.mk`。
资源生成规则建议写在变量声明之后；默认目标固定为 `all`。

`test_resolution.c` 仍仅在 `FB_RESOLUTION_TEST=1` 时发现和安装。
`sh.c` 会编译及发布，但 `/bin/sh` 保留为 BusyBox 链接。其他同名
BusyBox applet 的链接会让位于发现的原生程序。

构建回归检查包含在 `make test-host` 中，也可单独运行：

```bash
python3 tools/tests/test_user_build.py
```
