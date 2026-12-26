# 架构熵源接口

[公共接口](../../kernel/include/arch/random.h)定义质量标签和硬件取样原语。[公共实现](../../kernel/arch/random.c)负责组合样本，[随机池](../../kernel/random/random.c)负责初始化和重新播种。

## 1. 硬件接口

每种架构实现 `arch_random_probe_caps()`、`arch_random_strong64()` 和 `arch_random_weak64()`。能力位描述可用指令，实际取样仍可能失败。

## 2. 质量标签

| 标签 | x86_64 | AArch64 | 启动期额外来源 |
| --- | --- | --- | --- |
| `ARCH_ENTROPY_STRONG` | RDSEED | RNDRRS | UEFI 交接的 `boot_entropy` |
| `ARCH_ENTROPY_WEAK` | RDRAND | RNDR | — |
| `ARCH_ENTROPY_NONE` | 无可用样本 | 无可用样本 | — |

## 3. 调用约定

- `arch_random_get_entropy(out, &quality)` 成功时写入 32 字节并返回 `true`。取样失败时清零输出，质量为 `NONE`，返回 `false`。
- `arch_random_get_strong(out)` 只接受强熵。调用方须检查返回值。
- `kernel_random_get_strong(out)` 优先使用已就绪的强熵池，否则回退到架构接口。

## 4. 取样顺序

公共实现先尝试四次 64 位强熵取样。若无法填满缓冲区，则重新使用弱熵源填满全部 32 字节。一次输出只采用一种质量等级。

## 5. 初始化

### 5.1 固件交接

`random_init()` 优先使用 `BOOT_CONTEXT_HAS_BOOT_ENTROPY` 标记的 32 字节。没有固件种子时调用 `arch_random_get_entropy()`。

### 5.2 池状态

`STRONG` 和 `WEAK` 都使池进入就绪状态。`NONE` 使池保持未就绪。重新播种和用户态接口见[熵质量与随机池](../random/entropy-quality.md)。
