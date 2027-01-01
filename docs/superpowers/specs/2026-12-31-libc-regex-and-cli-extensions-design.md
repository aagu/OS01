# OS01 libc POSIX regex 与 CLI 字符串/选项扩展设计规格

日期：2026-12-31。状态：评审修订版（v2）。

## 1. 目标、范围与交付边界

本次设计为 OS01 `libc` 一次补齐两类高复用用户态基础能力，使后续一次 SDK 发布即可同时支撑 `os01-packages` 开启 BusyBox `grep`/`sed`/`awk`/`less` 正则搜索、清理 `dte` 私有正则 shim，以及移植 `pcre2` + `ag`（The Silver Searcher）等现代 CLI 工具：

1. **完整 POSIX BRE/ERE 正则引擎（`<regex.h>`）**：以 **musl 1.2.5** `src/regex/`（TRE 衍生实现，MIT 许可）替换当前 `libc/include/regex.h` 的 13 行空桩，提供真实的 `regcomp`、`regexec`、`regerror`、`regfree`，并将 `regex.h` 纳入 `scripts/audit_libc_api.py` 正式审计。
2. **CLI 常用选项与字符串扩展**：
   - `<getopt.h>`：`struct option`、`no_argument` / `required_argument` / `optional_argument`、`getopt_long()`、`getopt_long_only()`。
   - `<string.h>`：`memmem()`、`memrchr()`、`strcasestr()`。
   - `<limits.h>`：补齐 POSIX 常量 `MB_LEN_MAX`、`RE_DUP_MAX`、`CHARCLASS_NAME_MAX`。

### 明确边界与非目标

- **`scandir()` / `alphasort()` 已就绪**：经核查 `libc/include/dirent.h` 与 `libc/stdlib/scandir.c` 已完整实现并纳入 `dir` 审计组，本次不重复改动。
- **内核边界（`libk.a`）**：`libc/regex/*.c` 与 `getopt_long` / `getopt_long_only` **仅进入用户态 `libc.a` 与 `libc.so`，不进入 `libk.a`**（沿用 `scripts/audit_libc_api.py` 中 `LIBK_NOT_REQUIRED` 边界）。`memmem` / `memrchr` / `strcasestr` 为纯整型指针操作（`tolower` 在 `libc/ctype/ctype.c` 中为纯 ASCII 算术，无系统调用、无浮点、无全局状态），位于 `libc/string/` 随 `$(wildcard string/*.c)` 自然对 `libc` 与 `libk` 均可用，并在 `audit_libc_api.py` 中登记到 `LIBK_SHARED`。
- **不暴露 `<wchar.h>` / `<wctype.h>` / `<locale.h>`**：OS01 本次不新增宽字符或完整 locale 公共头，musl 正则引擎所需的 UTF-8 解码与 POSIX 字符类映射全部封闭在私有头 `libc/regex/musl_tre_compat.h`（留在源目录，不进 `libc/include/`，不发布到 sysroot）。
- **不修改 `os01-packages`**：BusyBox 配置开关、`dte` 移除 `dte_regex.c`、`pcre2` 与 `ag` 配方均属于下一阶段，在本次 SDK 发布后推进。

## 2. 上游来源与许可

沿用 `thirdpart/musl-libc-algorithms.manifest` 已建立的 vendoring 纪律：

- **上游归档**：`https://musl.libc.org/releases/musl-1.2.5.tar.gz`
- **归档 SHA256**：`a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`
- **许可**：MIT（仓库已有 `thirdpart/musl-libc-algorithms/COPYRIGHT`）

本次 vendored 文件清单及上游 SHA256（将追加记录到 `thirdpart/musl-libc-algorithms.manifest`）：

| 上游路径 | 目标路径 | 上游 SHA256 |
| :--- | :--- | :--- |
| `include/regex.h` | `libc/include/regex.h`（改写适配） | `4acf94cf0e0f14b2eb50accac93fee886fcc4f821a9b7bb5347a5d035a027ad3` |
| `src/regex/tre.h` | `libc/regex/tre.h` | `e734e68decc33b5ee983db12cabcbdd2589c2d16088677228087b0e5dc365cf3` |
| `src/regex/tre-mem.c` | `libc/regex/tre-mem.c` | `4721979ce365a395fd7644335c847a8a97913e87f14348641f7f199b57b93e28` |
| `src/regex/regcomp.c` | `libc/regex/regcomp.c` | `56b0a765e084a5cd3ed7113a893b50d259265ba76b6bea98889c45d7aec302a0` |
| `src/regex/regexec.c` | `libc/regex/regexec.c` | `072e8a1092c98830b48e784fb74ce486f7c39e27207f79f1dd161e2c5d86ba77` |
| `src/regex/regerror.c` | `libc/regex/regerror.c` | `72b3ab9c63c88c43aa37c4a4d4a89d07f892f42cbbf8801806b7b40135466bb9` |

`src/regex/fnmatch.c` 与 `src/regex/glob.c` 不导入（OS01 已有 `libc/string/fnmatch.c` 与 `libc/stdlib/glob.c`）。

## 3. 公开头文件与 ABI 契约

### 3.1 `libc/include/regex.h`

替换原 13 行空桩，保证单头文件自包含（仅依赖 `<stddef.h>` 与 `<sys/cdefs.h>`）、多 TU 包含无重定义、C++17 `extern "C"` 兼容（函数参数使用 `__restrict`，与 `libc/include/stdio.h` 和 `libc/include/string.h` 保持一致）：

```c
typedef ptrdiff_t regoff_t;

typedef struct re_pattern_buffer {
    size_t re_nsub;
    void *__opaque, *__padding[4];
    size_t __nsub2;
    char __padding2;
} regex_t;

typedef struct {
    regoff_t rm_so;
    regoff_t rm_eo;
} regmatch_t;

int regcomp(regex_t *__restrict preg, const char *__restrict regex, int cflags);
int regexec(const regex_t *__restrict preg, const char *__restrict string,
            size_t nmatch, regmatch_t pmatch[__restrict], int eflags);
size_t regerror(int errcode, const regex_t *__restrict preg,
                char *__restrict errbuf, size_t errbuf_size);
void regfree(regex_t *preg);
```

常量取值与 musl 1.2.5 / POSIX 保持一致：
- `regcomp` 标志：`REG_EXTENDED (1)`、`REG_ICASE (2)`、`REG_NEWLINE (4)`、`REG_NOSUB (8)`
- `regexec` 标志：`REG_NOTBOL (1)`、`REG_NOTEOL (2)`
- 错误码：`REG_OK (0)`、`REG_NOMATCH (1)`、`REG_BADPAT (2)`、`REG_ECOLLATE (3)`、`REG_ECTYPE (4)`、`REG_EESCAPE (5)`、`REG_ESUBREG (6)`、`REG_EBRACK (7)`、`REG_EPAREN (8)`、`REG_EBRACE (9)`、`REG_BADBR (10)`、`REG_ERANGE (11)`、`REG_ESPACE (12)`、`REG_BADRPT (13)`、`REG_ENOSYS (-1)`

**ABI 变更说明**：旧空桩中 `typedef int regex_t;` 与 `typedef int regmatch_t;` 属于不可用的占位定义，且 `os01-packages` 当前无任何已发布包直接链接 `libc.so` 的空桩 `regcomp`/`regexec`（`busybox` 关闭了 `CONFIG_GREP`，`dte` 使用私有静态对象 `dte_regex.o`）。随新 SDK 发布后，所有包按新 ABI 统一构建即可。

### 3.2 `libc/include/limits.h`

新增 POSIX 常量（加 `#ifndef` 守卫以防重复定义）：
- `MB_LEN_MAX 4`（UTF-8 最大字节长度）
- `RE_DUP_MAX 255`（POSIX 规定的 `{m,n}` 重复次数上限最小值，musl 同值）
- `CHARCLASS_NAME_MAX 14`（POSIX 字符类名最大长度，musl `regcomp.c` 依赖）

### 3.3 `libc/include/getopt.h`

在现有 `getopt()` 声明之上新增：

```c
struct option {
    const char *name;
    int has_arg;
    int *flag;
    int val;
};

#define no_argument       0
#define required_argument 1
#define optional_argument 2

int getopt_long(int argc, char *const argv[], const char *optstring,
                const struct option *longopts, int *longindex);
int getopt_long_only(int argc, char *const argv[], const char *optstring,
                     const struct option *longopts, int *longindex);
```

### 3.4 `libc/include/string.h`

新增三个标准/GNU 扩展函数声明：

```c
void *memmem(const void *haystack, size_t haystacklen,
             const void *needle, size_t needlelen);
void *memrchr(const void *s, int c, size_t n);
char *strcasestr(const char *haystack, const char *needle);
```

## 4. 详细设计与适配 diff

### 4.1 musl 1.2.5 POSIX `regex` 适配（`libc/regex/`）

目录布局：

```text
libc/regex/musl_tre_compat.h   (OS01 私有兼容头，不进入 sysroot)
libc/regex/tre.h               (vendored，适配)
libc/regex/tre-mem.c           (vendored，适配)
libc/regex/regcomp.c           (vendored，适配)
libc/regex/regexec.c           (vendored，适配)
libc/regex/regerror.c          (vendored，适配)
```

`libc/Makefile` 在 `LIBC_C_SOURCES` 中追加 `$(wildcard regex/*.c)`，**不**加入 `LIBK_C_SOURCES`。

逐项适配 diff（全量记录于 `thirdpart/musl-libc-algorithms.manifest`）：

1. **移除 `<wchar.h>` / `<wctype.h>` 依赖**：`tre.h` 与 `regexec.c` 移除 `#include <wchar.h>` 和 `#include <wctype.h>`，由 `tre.h` 统一 `#include "musl_tre_compat.h"`。
2. **避免 `wchar_t` 类型冲突**：不在 `musl_tre_compat.h` 中 `typedef wchar_t`（防止宿主测试编译时与宿主/编译器 `<stddef.h>` 定义冲突）；改为在 `musl_tre_compat.h` 中定义 `typedef int32_t tre_char_t;`、`typedef uint32_t tre_cint_t;`、`typedef unsigned int tre_ctype_t;`，并将 `regcomp.c` 中仅有的 2 处局部变量 `wchar_t wc;`（第 536 行 `parse_bracket_terms` 与第 798 行 `parse_atom`）直接改为 `tre_char_t wc;`。同时移除 `tre.h` 第 70 行未使用的 `#define tre_strlen wcslen`。
3. **严格 RFC 3629 UTF-8 `os01_tre_mbtowc`**（在 `musl_tre_compat.h` 内，`#define mbtowc os01_tre_mbtowc`）：
   - `s == NULL` 返回 `0`（无状态编码）。
   - `n == 0` 返回 `-1`。
   - `*s == '\0'` 写入 `*pwc = 0`（若 `pwc != NULL`）并返回 `0`。
   - 合法 1–4 字节 UTF-8 写入码点并返回字节数 `1..4`；拒绝过长编码（overlong）、UTF-16 代理对 `0xD800..0xDFFF`、超出 `0x10FFFF` 及截断序列，返回 `-1`。
   - **安全处理 `n == (size_t)-1` 与短缓冲区**：实现中**禁止**先判断 `if (n < 4)` 再解码；必须先根据首字节确定预期字节数 `k`（1..4），再按需检查 `n < k` 及每个续字节是否满足 `(b & 0xC0) == 0x80`（NUL `0x00` 自动失败，永不越界读取 NUL 之后内存）。
   - 与 musl `regexec.c` 一致：输入串中遇到非法 UTF-8 字节序列时，`mbtowc` 返回 `-1`，`regexec` 安全退出并返回 `REG_NOMATCH`（不崩溃、不越界）。
4. **POSIX 字符类与大小写折叠（C.UTF-8 ASCII 语义）**：
   - `tre_isalnum`..`tre_isxdigit` 与 `tre_tolower` / `tre_toupper`：对 `c < 128` 委托 `<ctype.h>`，对 `c >= 128` 分类函数返回 `0`、大小写转换原样返回 `c`。
   - `tre_ctype(const char *name)` / `tre_isctype(tre_cint_t c, tre_ctype_t class)`：支持全部 12 个标准 POSIX 类名（`alnum`, `alpha`, `blank`, `cntrl`, `digit`, `graph`, `lower`, `print`, `punct`, `space`, `upper`, `xdigit`），未知类名返回 `0`（触发 `regcomp` 返回 `REG_ECTYPE`）。
5. **内部符号改名与隐藏可见性**：
   - `tre.h` 中的 `hidden` 宏改为 `__attribute__((visibility("hidden")))`。
   - 将非 static 内部函数 `tre_mem_new_impl` / `tre_mem_alloc_impl` / `tre_mem_destroy` 改名为 `__os01_tre_mem_new_impl` / `__os01_tre_mem_alloc_impl` / `__os01_tre_mem_destroy`，避免静态链接 `libc.a` 时的全局符号污染，同时不导出到 `libc.so` 动态符号表。
6. **`alloca` 与 `NDEBUG` 说明**：`tre.h` 中 `tre_mem_newa` / `tre_mem_alloca` 本身受 `#ifdef TRE_USE_ALLOCA` 保护且 `regcomp.c`/`regexec.c` 均未定义该宏，直接删除该死代码段以防误启用；`tre.h` 已定义 `#define NDEBUG`，`assert()` 保持空操作。
7. **`regerror.c` 去 locale 化与边界加固**：
   - 移除 `#include "locale_impl.h"` 与 `LCTRANS_CUR(s)`，直接输出英文消息。
   - 对 `e < 0`（如 `REG_ENOSYS = -1`）显式映射至 `"Unknown error"`，防止负值递减遍历越界。
   - 对未用参数 `preg` 加 `(void)preg;`，确保 `-Wall -Wextra` 零警告。
8. **线程安全**：musl `regexec()` 每次匹配在堆上独立分配临时状态且只读访问 `const regex_t *preg`，依赖已线程安全的 `malloc`/`calloc`/`free`，可安全用于多线程并发匹配同一编译后的 `regex_t`。

### 4.2 `getopt_long()` / `getopt_long_only()`（`libc/unistd/getopt.c`）

与现有 `getopt()` 共享同一套全局状态（`optind`, `optarg`, `opterr`, `optopt`）及内部字符游标 `optpos`：

- **统一核心函数** `getopt_internal(argc, argv, optstring, longopts, longindex, long_only, allow_permute)`：
  - **向后兼容 `getopt()`**：`getopt()` 传入 `longopts = NULL, allow_permute = 0`，**完整保留现有 `libc/unistd/getopt.c` 遇首个非选项参数即停止的行为**，不破坏任何既有 OS01 调用方；`getopt_long()` 与 `getopt_long_only()` 默认传入 `allow_permute = 1`（除非 `optstring` 前导 `+` 或 `-`），满足 `ag` 等 GNU CLI 工具将非选项参数与选项混排（如 `ag pattern --color dir/`）的需求。
  - **重置语义**：`optind == 0` 时重置 `optind = 1`, `optpos = 1`, `optarg = NULL`, `optopt = 0`。
  - **前导修饰符修复**：循环解析 `optstring` 前导的 `+`、`-`、`:`（支持 `+:`、`-:` 组合，修复现有单次 `if/else if` 漏解析组合标志的问题）。
  - **参数重排（`allow_permute == 1` 且非 `+`/`-`）**：遇非选项参数记录区间 `[nonopt_start, nonopt_end)`，找到后续选项后通过原地三次反转（无堆分配）将该选项及其参数前移，使扫描结束后 `argv[optind..argc-1]` 集中存放所有非选项参数；遇到单独的 `"--"` 时将其移至选项区末尾后跳过并终止扫描。
  - **长选项匹配**：
    - `--name` / `--name=value`（`long_only` 模式下单横线 `-name` 先尝试长选项，无匹配且不含 `=` 时回退短选项）。
    - 精确匹配优先；否则支持**唯一前缀缩写**匹配；多候选且无精确匹配时视为歧义错误（返回 `'?'`，`optopt = 0`）。
    - `has_arg == no_argument` 却带 `=value`：返回 `'?'`（若 `flag == NULL` 则设置 `optopt = opt->val`）。
    - `has_arg == required_argument`：优先取 `=value`，否则取 `argv[++optind]`；若已到末尾则返回 `':'`（`:` 模式）或 `'?'`。
    - `has_arg == optional_argument`：仅当存在 `=value` 时赋值 `optarg`，否则 `optarg = NULL`（不吞下一个 `argv`）。
    - `longindex != NULL` 时回填匹配项索引；`opt->flag != NULL` 时写入 `*opt->flag = opt->val` 并返回 `0`，否则返回 `opt->val`。
  - **无 `<stdio.h>` 依赖（避免宿主测试崩溃）**：`test_libc_core_suite` 链接 `getopt.c` 但不链接 OS01 `stdio_file.o`，若在 `getopt.c` 内调用 `fprintf(stderr, ...)` 会把 OS01 哨兵 `(FILE*)3` 传给宿主 glibc `fprintf` 导致段错误。因此 `getopt.c` **不引入 `<stdio.h>`**，沿用现有 `getopt.c` 的无 `stderr` 输出约定（或仅在 `#if defined(__is_libc)` 下通过 `write(2, ...)` 输出极简诊断，宿主编译自动静默，零 `stdio` 耦合）。本次采用 `#if defined(__is_libc)` 下 `write(2, ...)` 输出诊断（仅当 `opterr != 0 && !colon_mode`），`OS01_HOST_TEST` 下不调用 `write`。

### 4.3 `memmem()`、`memrchr()`、`strcasestr()`（`libc/string/`）

新增三个独立源文件（不膨胀 `extras.c`，便于按需归档链接与独立单测）：

- **`libc/string/memmem.c`**：
  - `needlelen == 0` → 返回 `(void *)haystack`；`needlelen > haystacklen` → 返回 `NULL`；`needlelen == 1` → 委托 `memchr(haystack, *(const unsigned char *)needle, haystacklen)`。
  - 2–4 字节采用轻量级滑窗比较；通用长度采用 **Two-Way 字符串匹配算法**（$O(n + m)$ 最坏时间复杂度、$O(1)$ 空间复杂度、零堆分配），避免病态重复输入退化为 $O(nm)$。
- **`libc/string/memrchr.c`**：
  - 从 `p = (const unsigned char *)s + n` 递减扫描（先判 `n-- > 0` 再解引用 `*--p`），避免产生 `s - 1` 的未定义指针算术；命中返回 `(void *)p`，否则返回 `NULL`。
- **`libc/string/strcasestr.c`**：
  - `needle[0] == '\0'` 返回 `(char *)haystack`。
  - 使用 ASCII 大小写折叠（`tolower((unsigned char)c)`）逐位匹配，零堆分配。

## 5. 审计门禁、测试矩阵与验收标准

### 5.1 `scripts/audit_libc_api.py` 与 `hosttests/cases/test_libc_api.c` 更新

- **`scripts/audit_libc_api.py`**：
  - 从 `EXCLUDED_HEADERS` 移除 `"regex.h"`。
  - 在 `API_GROUP_HEADERS` 中新增 `"regex.h": ["regcomp", "regexec", "regerror", "regfree"]`，并在 `API_GROUP_HEADERS["getopt.h"]` 追加 `"getopt_long"`, `"getopt_long_only"`，在 `API_GROUP_HEADERS["string.h"]` 追加 `"memmem"`, `"memrchr"`, `"strcasestr"`（确保 `classified` 头文件检查与声明审计一致）。
  - 在 `API_GROUPS` 中新增 `"regex"` 组（`"owned": {"regex.h": ["regcomp", "regexec", "regerror", "regfree"]}`, `"require_user_export": True`）与 `"cli_ext"` 组（`"owned": {"getopt.h": ["getopt_long", "getopt_long_only"], "string.h": ["memmem", "memrchr", "strcasestr"]}`, `"require_user_export": True`），并将两者加入 `ENABLED_GROUPS`。
  - 在 `LIBK_SHARED` 追加 `"memmem"`, `"memrchr"`, `"strcasestr"`；`LIBK_NOT_REQUIRED` 保留 `regcomp`, `regexec`, `regerror`, `regfree` 并追加 `getopt_long`, `getopt_long_only`。
  - 确认 `python3 scripts/audit_libc_api.py --audit` 在双架构下输出 `[audit] OK`。
- **`hosttests/cases/test_libc_api.c`**：
  - 替换 `api_regex_stub_baseline`（原用例断言旧空桩对不匹配串返回 `0`）：`regex.h` 移出 `EXCLUDED_HEADERS` 后将自动参与头文件自包含、双 TU 链接无重定义与 `-std=c++17` 兼容检查；原 `api_regex_stub_baseline` 更新为验证新 `<regex.h>` 暴露真实 `regoff_t`/`rm_so`/`rm_eo` 与非内联外部符号声明（避免旧基线用例在 `make test-host` 下立即失败）。

### 5.2 宿主单元测试（`hosttests/cases/`）

新增 3 个宿主测试二进制，均按 OS01 规范添加 `/* @os01-test ... link: <name> ... */` 元数据头、在 `hosttests/mk/libc.mk` 配置 `LINK_CFLAGS_<name>` / `LINK_GROUP_<name>`，并执行 `make regen-test-catalog` 更新生成文件后通过 `check-test-catalog`：

1. **`test_libc_regex.c`**（`link: libc-regex`）：
   - BRE 与 ERE 语法（字面量、`.`、`^`/`$`、`*`/`+`/`?`、`{m,n}`、分组 `()` / `\(...\)`、分支 `|`、字符集 `[a-z]`/`[^0-9]`、12 个 `[:class:]`）。
   - 子表达式捕获 `re_nsub` 与 `pmatch[0..n]` 偏移校验、反向引用 `\1`..`\9`。
   - 全部标志：`REG_ICASE`、`REG_NEWLINE`（跨行 `^`/`$` 与 `.` 不匹配 `\n`）、`REG_NOSUB`、`REG_NOTBOL`、`REG_NOTEOL`。
   - 错误路径：非法模式返回对应 `REG_*` 错误码（`REG_EBRACK`/`REG_EPAREN`/`REG_EBRACE`/`REG_BADBR`/`REG_ERANGE`/`REG_ESUBREG`/`REG_ECTYPE`/`REG_EESCAPE`/`REG_BADRPT`），`regerror()` 返回值含 NUL 长度、截断缓冲区行为及 `REG_ENOSYS` 负值安全处理。
   - UTF-8 边界：多字节字面量/字符集/`.` 匹配、非法 UTF-8（过长编码、代理对、截断字节）安全返回 `REG_NOMATCH` 或 `REG_BADPAT` 且不越界。
   - `RE_DUP_MAX`（255 成功，256 返回 `REG_BADBR`）。
   - 重复 `regcomp`/`regfree` 无泄漏，以及多线程并发 `regexec` 同一 `regex_t` 无竞争。
2. **`test_libc_getopt_long.c`**（`link: libc-getopt-long`）：
   - 短选项、长选项（`--opt=val` 与 `--opt val`）、`no_argument`/`required_argument`/`optional_argument`、`flag != NULL` 与 `flag == NULL`、`longindex` 回填。
   - 唯一前缀缩写匹配与歧义报错。
   - `getopt_long` 默认重排模式、前导 `+`、前导 `-`、前导 `:`、`+:`/`-:` 组合、`--` 终止符、`optind = 0` 重置。
   - `getopt_long_only` 单横线长选项匹配与回退短选项。
   - 回归验证普通 `getopt()` 保持遇首个非选项停止语义，且 `test_libc_core_suite` 全量通过。
3. **`test_libc_string_ext.c`**（`link: libc-string-ext`）：
   - `memmem`：空 needle、needle 长于 haystack、含内嵌 `\0` 字节、首/尾命中、重叠模式、Two-Way 长模式与病态重复串 `a...ab` 性能与正确性。
   - `memrchr`：`n == 0`、多次出现取最后一次、首字节/末字节命中、含 `\0` 与高位字节 `0x80..0xFF`。
   - `strcasestr`：空 needle、混合大小写、部分前缀回溯、无匹配。

### 5.3 Guest 端到端验证（`user/systest/test_libc.c` + 双架构 QEMU）

- 在 `user/systest/test_libc.c` 移除旧的“regex is T1 stub”注释，新增动态链接 `/lib/libc.so` 实测用例（`SYSTEST_CASE_EX`）：
  - `regcomp`/`regexec`/`regerror`/`regfree`（BRE/ERE/捕获/ICASE/NEWLINE/错误码）。
  - `getopt_long`（长短混合 + 重排 + `--`）。
  - `memmem`/`memrchr`/`strcasestr` 核心断言。
- 验收门禁：
  - `python3 scripts/audit_libc_api.py --audit`
  - `make PROFILE=x86_64-clang check-test-catalog test-host`
  - `make PROFILE=x86_64-clang lib kernel.bin validate-uefi OS01_SYSTEST=1 user`
  - `make PROFILE=aarch64-clang lib OS01_SYSTEST=1 user` + `audit_user_pie.py`
  - 双架构（`x86_64` 与 `aarch64`）无头 QEMU `systest` 全量通过。
- 文档同步：更新 `docs/libc/libc.md`，将“第 1 条：POSIX 正则未实现”从已知缺口移至已完成能力清单，并补充 `getopt_long` 与 `memmem`/`memrchr`/`strcasestr` 记录。
