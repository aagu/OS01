# OS01 用户态 libc

本文描述 OS01 **用户态** libc（`libc.a`）当前提供的接口、语义边界与已知限制，以及
如何运行它的验证。

> 内核侧的 `libk.a` 是 libc 的子集（kernel-only 的那一半），它的接口边界见
> [架构总览](../architecture.md)。本文只讲用户态。

- 公开头：`libc/include/`（`<stdio.h>`、`<stdlib.h>`、`<unistd.h>`、`<time.h>`、`<dirent.h>`…）
- 生产实现：`libc/{stdio,stdlib,unistd,time,ctype,string,net,errno}/`
- 归档：`build/<profile>/staging/libc/usr/lib/libc.a`（用户态）、`build/<profile>/lib/lib/libk.a`（内核侧）

---

## 1. 当前覆盖的接口组

下表是计划覆盖表（`docs/superpowers/plans/2026-11-08-libc-completion.md`）的落地状态。
每一行都有 **host 组**（宿主上跑生产对象）的证据；**guest 证据**（QEMU 里跑真实 guest）
覆盖其中 10 组（alloc / env / stdio / integer / float / scan / time / path-exec / dir /
append）外加 shutdown（由 guest 的 nettest 用例验收）—— 详见验收报告 §4.1。

| 组 | 交付任务 | 接口 | host 组用例 | 提交 |
|---|---|---|---|---|
| api | T1 | 全部公开头的自包含/单定义/C linkage 契约 | `test_libc_api`（5 例） | `eb530767`、`bd7dd393`、`e8faf7eb` |
| alloc | T2 | `malloc`/`calloc`/`realloc`/`free`/`reallocarray`/`posix_memalign`/`aligned_alloc` | `test_libc_alloc`（7 例） | `9777ead1`、`e727a705`、`de424d15` |
| env | T3 | `getenv`/`setenv`/`unsetenv`/`putenv`/`clearenv` | `test_libc_environ`（9 例） | `bc9bfbb3`、`41675a69` |
| shutdown | T4 | `shutdown` 接真实 syscall | `test_libc_shutdown`（3 例） | `fa26649f` |
| stream | T5 | `feof`/`ferror`/`clearerr`/`ungetc`（含 unlocked 版）与标准流生命周期 | `test_libc_stream_state`（13 例 / 324 断言） | `cec5e02c` |
| append | T6 | 内核真实 `O_APPEND` 原子追加（跨独立 fd/节点） | `test_vfs_append`（9 例） | `8f1f00d6` |
| io | T7 | `fopen`/`fdopen`/`fclose`/`fread`/`fwrite` + 真实 `fcntl` | `test_libc_stream_suite`（io 组 13 例） | `df385814` |
| line | T8 | `fgetc`/`getc`/`putc`/`fileno`/`fgets`/`getdelim`/`getline`（含 unlocked 版） | `test_libc_stream_suite`（line 组 11 例） | `3fd09345`、`a37cd43f` |
| format | T9 | `dprintf`/`vdprintf`/`asprintf` + `fseek`/`fseeko`/`ftell`/`ftello`/`rewind`/`freopen` | `test_libc_stream_suite`（format 组 10 例） | `286b95d2`、`a37cd43f` |
| integer | T10 | `strtol`/`strtoul`/`strtoll`/`strtoull`/`atoi`/`atol`/`atoll`/`strtoimax`/`strtoumax` | `test_libc_parse_suite`（integer 组 8 例） | `606fc3c0` |
| float | T11 | `strtod`/`strtof`/`strtold`/`atof`（按目标精度） | `test_libc_parse_suite`（float 组 4 例） | `7815e7ac` |
| scan | T12 | `sscanf`/`vsscanf`（宽度、长度修饰符、`%n`、扫描集） | `test_libc_parse_suite`（scan 组 13 例） | `825141c2`、`1d0ebc97` |
| time | T13 | `gmtime`/`localtime`/`_r`、`mktime`、`strftime`、`strptime`、`asctime`/`ctime`/`_r`、`tzset`、`timegm`、`difftime`、`clock` | `test_libc_time`（10 例） | `4dcf0693`、`b7c33ba6` |
| path | T14 | `realpath` + `execl`/`execlp`/`execle`（`execvp` 的 PATH 搜索） | `test_libc_path`（24 例） | `7aeb732a`、`5f2d8936`、`77061c8d` |
| dir | T15 | `opendir`/`readdir`/`closedir`/`dirfd`/`fdopendir`/`scandir`/`alphasort` | `test_libc_dir`（19 例） | `785e676f`、`22d2d5c3` |
| regex | REGEX/M1 | POSIX BRE/ERE `regcomp`/`regexec`/`regerror`/`regfree`（musl 1.2.5 TRE）与 `<limits.h>` 常量 | `test_libc_regex`（7 例） | 见本分支提交 |
| cli_ext | CLI_EXT/M2 | `getopt_long`/`getopt_long_only` 与 `memmem`/`memrchr`/`strcasestr` | `test_libc_getopt_long`（8 例）、`test_libc_string_ext`（4 例） | 见本分支提交 |

旧各行用例数是 **2026-11-09 实测**的，regex 与 cli_ext 行是 **2027-01-01 实测**的（直接跑 `build/x86_64-clang/host-test/*.elf` 的汇总行）。

**当前仍未实现**：`glob`/`globfree` 匹配（连同 `fnmatch` 完整 flags 改造）。POSIX 正则引擎（musl 1.2.5 TRE）与 GNU CLI/字符串扩展已于 2026-12-31 补齐，详见 §5。

---

## 2. 怎么跑验证

```bash
# 全部已交付的 host 组（15 组）
make PROFILE=x86_64-clang test-libc-host LIBC_CASE=all

# 单组（case 名单：api alloc env shutdown stream append io line format
#       integer float scan time path dir regex all）
make PROFILE=x86_64-clang test-libc-host LIBC_CASE=path

# 公开头契约审计（两个 profile）
python3 scripts/audit_libc_api.py --check-headers --include-dir libc/include
python3 scripts/audit_libc_api.py --profile aarch64-clang --check-headers --include-dir libc/include

# guest 端到端（用例表 119 条：118 条通过 + 1 条 SKIP；
#   108 条原有 + T17 的 10 条 libc 验收用例）
make OS01_SYSTEST=1 test-syscall

# RED 复现（这两个是"预期的失败"，退出码非零就是复现成功）
make PROFILE=x86_64-clang test-libc-path-red
make PROFILE=x86_64-clang test-libc-dir-red
```

`regex` 与 `cli_ext` 组已接入 `audit_libc_api.py --audit`、`test_libc_regex` / `test_libc_getopt_long` / `test_libc_string_ext`（host 单元测试）以及 `64_libc_regex` / `66_libc_cli_ext`（guest `systest` 端到端用例）。

---

## 3. 语义要点（容易踩的地方）

**堆加固（2026-11-18）**：`libc/stdlib/malloc.c` 引入 32 字节 block header（`magic` + `req_size` + `canary`）、16 字节尾 redzone（`0xFD`）与 free 后毒化（`0xDE`），在 `free`/`realloc` 实时校验 double-free、头损坏/下溢、尾溢出与越界/未对齐指针，命中时向 `stderr` 报错并 `raise(SIGABRT)` 终止（`test_libc_alloc` + `test-syscall` 123 项通过）。

**printf 的长度修饰符。** 格式化核心 `vformatter`（`libc/stdio/vsprintf.c`）识别 `h` / `l` / `ll` / `L` / `Z` / `z`：`l` 取 `long`；`ll`、`L`、`Z` 取 `long long`（`L`/`Z` 是本实现沿用的历史拼写，非标准）；`z` 取 `size_t`——`%zu`/`%zo`/`%zx`/`%zX` 读 `size_t`，`%zd`/`%zi` 读 `ssize_t`，`%zn` 写 `size_t *`；`h` 目前仍按 `int` 处理。`z` / `j` / `t`（C99 `size_t` / `intmax_t` / `ptrdiff_t`，其中 `j` 与 `t` 于 `d4aab97` 补齐）**只**对 `d`/`i`/`o`/`u`/`x`/`X`/`n` 有效——`%zs`、`%zc`、`%zf` 这类无效规格**原样输出且不消费 `va_arg`**（消费一个类型不对的参数会让后面所有转换错位）。

**GNU `%m`。** 用户态 `vformatter` 支持 `%m`：按 `%s` 的宽度/精度/对齐规则输出 `strerror(errno)`，不消费 `va_arg`（busybox 以 `STRERROR_FMT="%m"` 构建，ash 的 `cd` 等报错依赖它）。`libk` 没有全局 `errno` 符号，内核侧 `%m` 仍输出字面量。

**非标准 `FILE*` 的 4 KiB 惰性写缓冲（`4566503`）。** 普通文件流在首次写入时按需启用 4 KiB 写缓冲，在缓冲满、`fflush`/`fclose`/`fseeko`/`ftello`/`freopen`、写后转读及进程 `exit()` 时自动冲刷，避免逐字节 `fputc` 造成 `write(2)` 放大。

**流的条数上限 32。** `OPEN_FILES_MAX = 32`（`libc/stdio/stdio_file.c`）：同一时刻最多
32 个普通流。超出的 `fopen` 失败。

**`execvp()` 的 PATH 语义。**
- `PATH` **未设置** → 搜 libc 自己的默认路径 `/bin`（POSIX 把默认值留给实现；glibc 用
  `confstr(_CS_PATH)`，本机是 `/bin:/usr/bin`）。
- `PATH` **设为空串** → 读作**一个空段**，即**当前目录**（glibc 同此：当前目录里的同名
  程序会被执行）。
- `PATH` 里的**空段** → 当前目录（`PATH=:/bin:` 会先试 `./prog`）。
- 候选是脚本（内核答 `ENOEXEC`）→ 交给 `/bin/sh`，并且交给 shell 的是**搜索到的候选
  完整路径**（不是裸名），调用方的 `argv[0]` 被丢弃 —— 与 glibc 同构。交给裸名会让
  shell 相对当前目录解析，脚本不在当前目录时找不到，更糟的是会执行当前目录里的另一个
  同名文件。

**目录条目集合。** 每个目录都以 `.` 和 `..` 开头（tmpfs 合成、ext2 存为真实条目），
所以 `readdir`/`scandir` 的条目数**包含这两个**。`d_off` 是**内核的 cookie**，libc 原样
抄写（OS01 内核写的是排序后位置 + 1）。

**`realpath()` 先解析符号链接再应用 `..`** —— 与 glibc 同构。`resolved == NULL` 时由
libc 分配缓冲区，**调用方负责 free**。

**动态加载。** `<dlfcn.h>` 提供 `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr`（实现位于 `libc/dlfcn/dlfcn.c`，符号合入 `libc.so`，sysroot 提供空 `libdl.a` 桩）；运行期解析、引用计数卸载、`RTLD_LOCAL`/`GLOBAL`/`DEFAULT`/`NEXT`/`NOLOAD`/`NODELETE` 与 `ld.so` futex 递归锁由动态链接器承担（`DYNLINK-M3`）。`RTLD_LAZY` 按 Eager 策略立即绑定。共享库 TLS（`PT_TLS`、每线程 DTV、`__tls_get_addr` 与 AArch64 `R_AARCH64_TLSDESC`）由 `ld.so` 与 `pthread_create`/退出回收联调（`DYNLINK-M4`）。

**时间。** 内核**没有 RTC**：`SYS_time` 返回开机计数，`CLOCK_REALTIME` 实为单调开机计数。
所以墙钟是不可信的，日历换算请用**固定时间戳**。`clock()`（CPU 时间）明确答"不可用"
（返回 -1），不假装有。

---

## 4. libm 基础代数集

`libm.a` 是**独立的第三个归档**（2026-11-21 落地），既不属于 `libc.a`，也不属于内核的
`libk.a`。它是 sysroot 里唯一会做数学计算的库。

### 4.1 符号集（19 个）

| 函数 | 变体 | 说明 |
|---|---|---|
| `fabs` | `fabsf` | 取绝对值（按位清符号位） |
| `copysign` | `copysignf` | 复制符号位 |
| `floor` | `floorf` | 向下取整 |
| `ceil` | `ceilf` | 向上取整 |
| `trunc` | `truncf` | 向零取整 |
| `round` | `roundf` | 四舍五入（远离零） |
| `fmod` | `fmodf` | 浮点取模 |
| `sqrt` | `sqrtf` | 平方根 |
| `cos` | — | 余弦（自包含 C11 硬件浮点实现） |
| `acos` | — | 反余弦（自包含 C11 硬件浮点实现） |
| `pow` | — | 幂函数（自包含 C11 硬件浮点实现） |

前 16 个基础代数符号来源于 **musl 1.2.5** vendored（SHA256 钉在
`thirdpart/musl-libc-algorithms.manifest`，MIT 许可）；`cos`/`acos`/`pow` 3 个双精度
函数为自包含 C11 实现（供通用用户态数学调用；`FONT-2` 后 `libgfx` TTF 后端为内存-only FreeType2 2.15.0、零 `libm` 依赖）。
`libc/include/math.h` 声明**恰为这 19 个**。

### 4.2 归属与调用方式

- **内核不链接 libm**：`libm.a` 不进 `libk.a`，内核保持 FP-free。`test-libc-api-audit`
  断言这 19 个符号**只**由 `libm.a` 导出——`libc.a` 与 `libk.a` 都不得定义它们。
- **静态调用方需显式链接 `-lm`**（如 `user/doom/app.mk` 及所有静态链接 `-lgfx` 的用户程序，`-lm` 排在 `-lgfx` 之后、`-lc` 之前）；动态库 `libgfx.so` 通过 `DT_NEEDED /lib/libm.so` 自动传递依赖。
- 归档位置：`build/<profile>/staging/libc/usr/lib/libm.a` 与 `libm.so`，随 sysroot generation 发布。

### 4.3 实现边界：内核隔离与用户态硬件浮点

16 个 vendored musl 基础代数符号保持原样（整数位语义与 NaN/负零保位不变）；
新增的 `cos`/`acos`/`pow` 直接使用标准 C11 硬件浮点运算。

历史上的用户态 `libm` 零浮点反汇编审计（`scripts/audit_libm_asm.py` / `test-libm-asm`）
源自早期尚未支持多架构用户态 FP/SIMD 上下文切换的阶段；随着 `x86_64` 与 `aarch64`
均已支持完整的 EL0 硬件浮点/SIMD 上下文保存与恢复，该用户态反汇编审计已过时并于
2026-12-27 移除。内核侧零浮点隔离继续由 `test-libc-api-audit`（`libk.a` 禁止导出
`libm` 符号）与内核编译参数（`-mgeneral-regs-only` / `-mno-sse`）保障。

### 4.4 怎么验证

```bash
# 符号归属：19 个符号只由 libm.a 导出
make PROFILE=x86_64-clang test-libc-api-audit
make PROFILE=aarch64-clang test-libc-api-audit

# 宿主对拍宿主 glibc（基础 16 符号按位比对 + cos/acos/pow <= 4 ULP）
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_math

# guest 实跑 libm 用例
make OS01_SYSTEST=1 test-syscall
```

### 4.5 剩余范围（未实现）

其余三角/对数/指数超越函数（除 `cos`/`acos`/`pow` 外）、`float` 版超越函数、`long double` 变体（x86_64 是 x87 80-bit、aarch64 是
binary128 quad）、复数函数、`fenv`（异常标志）**均未实现**，`math.h` 不声明它们。
`long double` 变体的排除是显式决定：x87 与 compiler-rt 软浮点都会把 OS01 当前没有的
依赖拖进来。

设计 spec：[`docs/superpowers/specs/2026-11-21-libm-design.md`](../superpowers/specs/2026-11-21-libm-design.md) ·
实施 plan：[`docs/superpowers/plans/2026-11-21-libm.md`](../superpowers/plans/2026-11-21-libm.md) ·
闭环记录：[`docs/changelog.md`](../changelog.md#2026-11-21) ·
构建指南：[`docs/build/build.md`](../build/build.md)

---

## 5. 已知限制

| # | 限制 | 说明 |
|---|---|---|
| 1 | **POSIX 正则（C locale / 字节语义）** | `libc/regex/` 已 vendored musl 1.2.5 TRE 引擎实现完整 POSIX BRE/ERE（`regcomp`/`regexec`/`regerror`/`regfree`，UTF-8 解码 + 仅 C locale 字符类，不含 `libk.a`）；非 ASCII Unicode 字符类（如中文 `[:alpha:]`）按 C locale 语义不匹配。 |
| 2 | **glob / globfree 未实现** | 计划已排除（连同为它增加的 fnmatch 改造）。`glob.h`/`fnmatch.h` 存在但不属于本轮覆盖范围。 |
| 3 | **只有 C locale** | 没有 `setlocale`，没有多字节/宽字符接口（无 `wchar_t`、无 `mbstowcs`）。`strftime` 的文本与 `%c`/`%x`/`%X` 都是 C locale 形态。 |
| 4 | **TZ 规则不按日期重算** | POSIX TZ 解析器支持 `UTC0`、`<±hh:mm>`、`Jn`、`n`、`Mm.w.d` 形式；同一进程里 `setenv("TZ", …)`/`unsetenv("TZ")` 会刷新缓存。但**换算规则不会按 broken-down time 的日期重新计算** —— 用同一 TZ 解析不同日期的 DST 边界时，偏移取自上次刷新的缓存。 |
| 5 | **`PATH_MAX` 用户程序看不到** | `libc/include/limits.h` 里有 `PATH_MAX 256`（含终止 NUL），并与内核 `VFS_NAME_MAX` 编译期绑定 + host 审计比对。但**用户态程序以 `-ffreestanding` 编译**，clang 自带的 resource `<limits.h>` 会屏蔽项目头 ⇒ 程序里 `PATH_MAX` **不可见**（hosted 的 host 测试组可见）。用户程序暂时只能写死 256。 |
| 6 | **同时最多 32 个普通流** | 见 §3。 |
| 7 | **`clock()` 无 CPU 时间** | 见 §3。 |
| 8 | **1/2/4 字节有符号扫描目标越界** | `sscanf` 往 `int`/`short` 等目标写超范围值时，OS01 **饱和**到 `INT_MIN`/`INT_MAX`；glibc 写 0/-1。C17 7.21.6.2p10 下两者都是 UB。8 字节有符号目标两者一致。 |
| 9 | **`scandir()` 的比较器转型** | 把 `int(*)(const struct dirent **, const struct dirent **)` 转型成 `qsort` 要求的 `int(*)(const void *, const void *)` 是 C 的 UB；本平台 ABI 下实测正确（glibc 内部是同一套写法）。 |
| 10 | **`long double` 是 x87 80 位** | `strtold` 保留 double 之外的位（guest 里 `0.1L != (long double)0.1`）。 |
| 11 | **整数转换越界答饱和值 + ERANGE** | `strtol`/`strtoll` 等越界时饱和到目标边界并置 `errno = ERANGE`（POSIX 要求）。 |
| 12 | **`pthread` 与信号量覆盖范围** | 双架构已闭环 `pthread_create`/`join`/`detach`/`exit`/`self`/`equal`、`pthread_attr_*`、`pthread_mutex_*`（`NORMAL`/`RECURSIVE`/`ERRORCHECK`）、`pthread_cond_*`、`pthread_once`、TSD `pthread_key_*`、`pthread_rwlock_*`、`pthread_barrier_*`、`pthread_atfork`（经 `libc/unistd/fork.c` 在 `SYS_fork` 前后按 LIFO prepare / FIFO parent & child 执行）以及无名 POSIX 信号量（`<semaphore.h>`：`sem_init`/`destroy`/`wait`/`trywait`/`timedwait`/`post`/`getvalue`）。**未实现**：命名信号量（`sem_open`/`sem_close`/`sem_unlink`）、线程取消（`pthread_cancel`）。 |
| 13 | **`fnmatch` 只消费 `FNM_NOESCAPE`** | `fnmatch` 已实现（`*` / `?` / `[]`），但 `libc/string/fnmatch.c:12` 的 `(void)flags;` 注释明说「most flags not supported」，**实际只有 `FNM_NOESCAPE` 被消费**（消费点在 `:55` 的 `*p == '\\' && !(flags & FNM_NOESCAPE)`），其余 flags 全忽略。 |

> 与 syscall 侧的对应缺口（`rt_sigaction`、FIFO `mkfifo`、AF_UNIX 抽象地址 /
> `SOCK_DGRAM`、解释器 ABI 裁决）
> 统一记在 [`../syscall/syscall.md`](../syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账)。

---

## 6. 消费者

libc 的主要使用方包括桌面、BusyBox 和内核的 `libk.a`。

- **桌面/Shell 与工具**：`user/wm_shell/`（三形态桌面 Shell）使用 `localtime`/`strftime` 渲染时钟；`user/monitor/`、`user/date`、`user/lsusb`、`user/lspci`、`user/ospkg/`、`user/bugreport/` 等分别使用目录遍历、时间与 I/O 接口；GUI-6D 之前的旧 `user/desktop/` 已退役。
- **BusyBox** 由 [os01-packages](https://github.com/aagu/os01-packages) 提供配方。`HAVE_GETLINE` 由 BusyBox
  自己的配置决定，libc 侧的 `getline` 是真实现。
- **内核侧 `libk.a`**：x86_64 与 aarch64 现共用**同一套架构中立的 freestanding 内核子集**
  （`ctype`/`errno`/`list`/`rbtree`/`string`/`malloc`/`calloc`/`reallocarray`/`strtol`/`sprintf`/`vsnprintf`/`vsprintf` 等），
  不包含用户态 syscall 包装与浮点对象，审计脚本使用统一的 `LIBK_SUPPORTED` 基线。
  `realpath` 在 libk 里仍保留为空壳（恒答 `NULL`，`#ifndef __is_libk` 隔离用户态实现），
  双架构导出完全一致。

---

## 7. 证据

- 逐任务的实施报告：`.superpowers/sdd/2026-11-08-libc-completion/task-*-report.md`
- 批审记录：同目录的 `review-*.md`
- 验收报告：[`docs/superpowers/reports/2026-11-08-libc-completion-validation.md`](../superpowers/reports/2026-11-08-libc-completion-validation.md)
- 计划与规格：[`docs/superpowers/plans/2026-11-08-libc-completion.md`](../superpowers/plans/2026-11-08-libc-completion.md)、
  [`docs/superpowers/specs/2026-11-08-libc-completion-design.md`](../superpowers/specs/2026-11-08-libc-completion-design.md)
