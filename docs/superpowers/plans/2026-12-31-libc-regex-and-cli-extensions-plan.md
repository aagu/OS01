# OS01 libc POSIX regex 与 CLI 字符串/选项扩展实施计划

> **依据规格**：[2026-12-31-libc-regex-and-cli-extensions-design.md](../specs/2026-12-31-libc-regex-and-cli-extensions-design.md)（v2，已评审通过）。
> **计划状态**：v2（评审修订版）。

**目标**：分 3 个独立可构建、可自动验收的垂直里程碑（M1–M3），在 OS01 `libc` 中落地基于 musl 1.2.5 的 POSIX BRE/ERE 正则引擎以及 `getopt_long`/`getopt_long_only`/`memmem`/`memrchr`/`strcasestr`，完成双架构（`x86_64-clang`、`aarch64-clang`）构建、符号与归档审计、宿主单测与无头 QEMU `systest` 闭环，为下一阶段 `os01-packages`（BusyBox `grep`/`sed`/`awk`、`dte` 去 shim、`pcre2` + `ag`）提供一次到位的新 SDK。

## 共同约定

- **分支与提交规范**：在干净工作区创建 `feat/libc-regex-cli-ext` 分支；每个垂直里程碑验收通过后形成独立可回溯提交，提交作者统一为 `aagu <aaguisme@gmail.com>`。
- **构建入口与环境变量**：所有 Make 命令从仓库根目录执行，统一传 `TMPDIR=/tmp`，日志管道启用 `set -o pipefail`。
- **主机测试注册与符号隔离规范**：
  - 每个新增 `hosttests/cases/test_libc_*.c` 均需包含 `/* @os01-test ... */` 元数据头、在 `config/test-scenarios.json` 中登记（或复用既有）`libc.*` 场景 ID，并在 `hosttests/mk/libc.mk` 配置 `LINK_CFLAGS_<name>` / `LINK_GROUP_<name>`，改动后执行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`（内含 `scenario_catalog.py --check`）并提交变更的生成文件。
  - 为防止宿主链接静默回退到宿主 glibc，三组新宿主测试统一仿照 `hosttests/mk/libc.mk` 中 `OS01_LIBM_PREFIX_DEFS` 的做法，通过 `-D<sym>=os01_<sym>` 前缀重命名编译 OS01 生产源码对象及测试文件，并保留 `$(LIBC_INC)` 以使用 OS01 自身的 `<regex.h>` / `<getopt.h>` / `<string.h>` 类型定义。
- **双架构同步验证**：每个里程碑均验证 `x86_64-clang` 与 `aarch64-clang` 的 `lib` 目标及 `test-libc-api-audit`（完整覆盖头文件与 `libc.a`/`libk.a`/`libm.a` 归档导出审计）。

---

## M1：POSIX `regex` 引擎（musl 1.2.5）+ 审计切换 + 宿主测试闭环

**涉及文件**：
- 修改：`libc/include/limits.h`、`libc/include/regex.h`、`libc/Makefile`、`thirdpart/musl-libc-algorithms.manifest`、`scripts/audit_libc_api.py`、`hosttests/cases/test_libc_api.c`、`hosttests/mk/libc.mk`、`config/test-scenarios.json`（及 `regen-test-catalog` 生成文件）
- 新增：`libc/regex/{musl_tre_compat.h,tre.h,tre-mem.c,regcomp.c,regexec.c,regerror.c}`、`hosttests/cases/test_libc_regex.c`

**实施步骤**：
- [ ] **1.1 取源与 SHA256 校验**：在 `/tmp` 临时目录下载 `musl-1.2.5.tar.gz`，核验归档 SHA256 为 `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`，解包并核对 `include/regex.h` 与 `src/regex/{tre.h,tre-mem.c,regcomp.c,regexec.c,regerror.c}` 6 个文件的上游 SHA256 与规格 §2 一致。
- [ ] **1.2 更新公开头**：
  - `libc/include/limits.h`：以 `#ifndef` 守卫新增 `MB_LEN_MAX 4`、`RE_DUP_MAX 255`、`CHARCLASS_NAME_MAX 14`。
  - `libc/include/regex.h`：替换 13 行空桩为规格 §3.1 的完整声明（`<stddef.h>` + `<sys/cdefs.h>`、`ptrdiff_t regoff_t`、`regex_t`、`regmatch_t`、全部 `REG_*` 常量、使用 `__restrict` 且支持 `extern "C"`）。
- [ ] **1.3 落地 `libc/regex/` 与 `musl_tre_compat.h`**：
  - 编写私有头 `libc/regex/musl_tre_compat.h`（不进 `libc/include/`）：定义 `tre_char_t` (`int32_t`)、`tre_cint_t` (`uint32_t`)、`tre_ctype_t` (`unsigned int`)；实现严格 RFC 3629 UTF-8 `os01_tre_mbtowc`（`#define mbtowc os01_tre_mbtowc`，先按首字节定长再逐字节校验，严禁前置 `n < 4` 检查）；实现 12 个 POSIX 字符类及 ASCII 大小写折叠。
  - 按规格 §4.1 逐项适配 `tre.h`（去 `<wchar.h>`/`<wctype.h>`/`tre_strlen`/`TRE_USE_ALLOCA`、`hidden` 改为 `__attribute__((visibility("hidden")))`、重命名 `__os01_tre_mem_*`）、`tre-mem.c`（同步符号改名）、`regcomp.c`（仅第 536、798 行 `wchar_t wc;` 改为 `tre_char_t wc;`）、`regexec.c`（去 `<wchar.h>`/`<wctype.h>`）、`regerror.c`（去 `locale_impl.h` 与 `LCTRANS_CUR`，加 `e < 0` 保护与 `(void)preg;`）。
  - 在 `libc/Makefile` 的 `LIBC_C_SOURCES` 追加 `$(wildcard regex/*.c)`，确保**不**加入 `LIBK_C_SOURCES`。
  - 更新 `thirdpart/musl-libc-algorithms.manifest`，完整记录 6 个文件的上游 SHA256 与适配 diff。
- [ ] **1.4 更新符号审计与 `test_libc_api`**：
  - `scripts/audit_libc_api.py`：从 `EXCLUDED_HEADERS` 移除 `"regex.h"`；在 `API_GROUP_HEADERS` 新增 `"regex.h": ["regcomp", "regexec", "regerror", "regfree"]`；在 `API_GROUPS` 新增 `"regex"` 组（`"owned": {"regex.h": [...]}`, `"require_user_export": True`）并加入 `ENABLED_GROUPS`；保持 4 个符号在 `LIBK_NOT_REQUIRED` 中。
  - `hosttests/cases/test_libc_api.c`：替换 `api_regex_stub_baseline`（移除旧空桩“假匹配”断言，改为验证新 `regex.h` 结构体成员与非内联声明契约，并让 `regex.h` 自动参与自包含、双 TU 与 `-std=c++17` 检查）。
- [ ] **1.5 编写宿主测试 `test_libc_regex.c`**：
  - 在 `config/test-scenarios.json` 登记 `libc.regex.posix` 场景（或复用对应场景），新增 `hosttests/cases/test_libc_regex.c`（`@os01-test`，`link: libc-regex`）。
  - 在 `hosttests/mk/libc.mk` 定义 `OS01_REGEX_PREFIX_DEFS := -Dregcomp=os01_regcomp -Dregexec=os01_regexec -Dregerror=os01_regerror -Dregfree=os01_regfree`，同时对 `libc/regex/*.c` 生产对象与 `test_libc_regex.o` 生效，并包含 `$(LIBC_INC)` 以使用 OS01 的 `regex.h` 与 `limits.h`，确保绝不静默链接宿主 glibc。
  - 覆盖 BRE/ERE、子表达式捕获与 `\1` 反向引用、全部 `REG_*` 标志、12 个 `[:class:]`、全部错误码与 `regerror` 截断/负值、UTF-8 合法与非法序列、`RE_DUP_MAX`（255/256）、多线程并发 `regexec`。
  - 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`。

**M1 独立验收命令**：
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
TMPDIR=/tmp make PROFILE=x86_64-clang test-libc-api-audit
TMPDIR=/tmp make PROFILE=aarch64-clang test-libc-api-audit
# 验证 libc.so 导出 4 个公开符号且不泄露 __os01_tre_mem_*，且 libk.a 不含 regcomp/regexec/regerror/regfree
nm -D --defined-only build/x86_64-clang/libc/lib/libc.so | grep -E " (regcomp|regexec|regerror|regfree|__os01_tre_mem)"
nm -D --defined-only build/aarch64-clang/libc/lib/libc.so | grep -E " (regcomp|regexec|regerror|regfree|__os01_tre_mem)"
! nm --defined-only build/x86_64-clang/libc/lib/libk.a | grep -E " reg(comp|exec|error|free)$"
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_api
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_regex
```

---

## M2：CLI 选项与字符串扩展（`getopt_long` + `memmem`/`memrchr`/`strcasestr`）+ 宿主测试闭环

**涉及文件**：
- 修改：`libc/include/getopt.h`、`libc/unistd/getopt.c`、`libc/include/string.h`、`scripts/audit_libc_api.py`、`hosttests/mk/libc.mk`、`config/test-scenarios.json`（及 `regen-test-catalog` 生成文件）
- 新增：`libc/string/memmem.c`、`libc/string/memrchr.c`、`libc/string/strcasestr.c`、`hosttests/cases/test_libc_getopt_long.c`、`hosttests/cases/test_libc_string_ext.c`

**实施步骤**：
- [ ] **2.1 实现 `getopt_long` / `getopt_long_only`**：
  - `libc/include/getopt.h`：新增 `struct option`、`no_argument`/`required_argument`/`optional_argument`、`getopt_long()`、`getopt_long_only()`。
  - `libc/unistd/getopt.c`：重构为共享内部核心 `getopt_internal(..., allow_permute)`：
    - `getopt()` 传入 `longopts = NULL, allow_permute = 0`，100% 保持现有遇首个非选项即停止的行为。
    - `getopt_long()` / `getopt_long_only()` 默认 `allow_permute = 1`（遇前导 `+`/`-` 时关闭重排）；循环解析 `+`/`-`/`:` 组合修饰符；实现原地三次反转参数重排、精确与唯一前缀缩写匹配、歧义报错、`--opt=val` / `--opt val` / `optional_argument`、`longindex` 与 `flag` 回填。
    - 诊断输出**不引入 `<stdio.h>` / `fprintf`**；在 `#if defined(__is_libc)` 守卫内 `#include <unistd.h>` 并通过 `write(2, ...)` 输出诊断，`OS01_HOST_TEST` 下保持静默，确保 `test_libc_core_suite` 零风险。
- [ ] **2.2 实现 `memmem` / `memrchr` / `strcasestr`**：
  - `libc/include/string.h`：新增三函数原型。
  - `libc/string/memmem.c`：空 needle、超长 needle、单字节委托 `memchr`、2–4 字节快速路径、通用长度 Two-Way $O(n+m)$ 零堆分配实现。
  - `libc/string/memrchr.c`：无未定义指针回退的反向扫描实现。
  - `libc/string/strcasestr.c`：ASCII 大小写不敏感子串搜索（使用 `<ctype.h>` 的 `tolower((unsigned char)c)`，安全兼容 `libk.a`）。
- [ ] **2.3 更新 `scripts/audit_libc_api.py`**：
  - 在 `API_GROUP_HEADERS["getopt.h"]` 追加 `"getopt_long"`, `"getopt_long_only"`；在 `API_GROUP_HEADERS["string.h"]` 追加 `"memmem"`, `"memrchr"`, `"strcasestr"`。
  - 在 `API_GROUPS` 新增 `"cli_ext"` 组（`"owned": {"getopt.h": [...], "string.h": [...]}`，`"require_user_export": True`）并加入 `ENABLED_GROUPS`。
  - 在 `LIBK_SHARED` 追加 `"memmem"`, `"memrchr"`, `"strcasestr"`；在 `LIBK_NOT_REQUIRED` 追加 `"getopt_long"`, `"getopt_long_only"`。
- [ ] **2.4 编写宿主测试**：
  - 在 `config/test-scenarios.json` 登记 `libc.getopt.long` 与 `libc.string.ext` 场景，新增 `hosttests/cases/test_libc_getopt_long.c`（`link: libc-getopt-long`）与 `hosttests/cases/test_libc_string_ext.c`（`link: libc-string-ext`）。
  - 在 `hosttests/mk/libc.mk` 配置符号前缀隔离：
    - `OS01_GETOPT_PREFIX_DEFS := -Dgetopt=os01_getopt -Dgetopt_long=os01_getopt_long -Dgetopt_long_only=os01_getopt_long_only -Doptarg=os01_optarg -Doptind=os01_optind -Dopterr=os01_opterr -Doptopt=os01_optopt`（同时用于 `getopt.c` 测试对象与 `test_libc_getopt_long.o`，且保留 `$(LIBC_INC)`）。
    - `OS01_STRING_EXT_PREFIX_DEFS := -Dmemmem=os01_memmem -Dmemrchr=os01_memrchr -Dstrcasestr=os01_strcasestr`（同时用于 `memmem.c`/`memrchr.c`/`strcasestr.c` 测试对象与 `test_libc_string_ext.o`）。
  - 覆盖 `getopt_long` 全模式/重排/缩写/歧义/`optional_argument`/`optind=0`/`getopt_long_only` 及 `getopt()` 停止回归；覆盖 `memmem`（含内嵌 `\0` 与病态重复串）、`memrchr`、`strcasestr` 全部边界。
  - 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`。

**M2 独立验收命令**：
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
TMPDIR=/tmp make PROFILE=x86_64-clang test-libc-api-audit
TMPDIR=/tmp make PROFILE=aarch64-clang test-libc-api-audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_core_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_getopt_long
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_libc_string_ext
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4
```

---

## M3：双架构 Guest `systest` 动态链接 E2E + 文档同步与交付

**涉及文件**：
- 修改：`user/systest/test_libc.c`、`docs/libc/libc.md`（若需在 CI 强制校验新增 AArch64 systest 用例，同步更新 `qemutests/aarch64_systest.py` 的 `REQUIRED_CASES` 及对应单测）

**实施步骤**：
- [ ] **3.1 新增 Guest `systest` 用例**：
  - 在 `user/systest/test_libc.c` 移除旧的“regex is T1 stub”注释，新增 `SYSTEST_CASE_EX` 用例 `66_libc_regex` 与 `67_libc_cli_ext`，在真实动态链接 `/lib/libc.so` 环境下验证：
    - `regcomp`/`regexec`/`regerror`/`regfree`（BRE/ERE、子表达式捕获、ICASE、NEWLINE、错误码与 `regfree`）。
    - `getopt_long` / `getopt_long_only`（长短混排 + 重排 + `--` + `optind=0`）。
    - `memmem` / `memrchr` / `strcasestr` 核心边界。
- [ ] **3.2 更新文档**：
  - `docs/libc/libc.md`：将“第 1 条：POSIX 正则未实现”移出已知缺口表，在已完成能力中记录 musl 1.2.5 POSIX `regex`、`getopt_long`/`getopt_long_only` 与 `memmem`/`memrchr`/`strcasestr`。
- [ ] **3.3 双架构全量构建与无头 QEMU E2E 验收**：
  - `x86_64-clang`：构建 `lib`、`kernel.bin`、`validate-uefi`、`OS01_SYSTEST=1 user` 与测试镜像，运行无头 QEMU `systest` 验证新增用例与既有 `libc` 用例全绿。
  - `aarch64-clang`：构建 `lib`、`OS01_SYSTEST=1 user`、`OS01_SYSTEST=1 image`（离线暂存 `QEMU_EFI.fd` 补齐至 64 MiB），运行 `tools/tests/audit_user_pie.py` 与 `_test-aarch64-run-systest`（或完整参数的 `qemutests/aarch64_systest.py`）验证全绿。
  - 整理 M1–M3 三个清晰提交并按偏好导出 `git format-patch` + `APPLY.md`（或准备 PR）。

**M3 独立验收命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-libc-api-audit
TMPDIR=/tmp make PROFILE=aarch64-clang test-libc-api-audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 image
TMPDIR=/tmp make PROFILE=aarch64-clang _test-aarch64-run-systest
```
