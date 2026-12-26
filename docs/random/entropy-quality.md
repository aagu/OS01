# 熵质量与随机池

[架构熵源接口](../arch/entropy-source-facade.md)描述硬件样本的等级。[随机池实现](../../kernel/random/random.c)记录池的质量和就绪状态。调用方可用 `random_get_pool_quality()` 和 `random_is_ready()` 查询。

## 重新播种

| 当前池 | 新样本 STRONG | 新样本 WEAK | 无新样本 |
| --- | --- | --- | --- |
| STRONG | 保持 STRONG | 保持 STRONG | 保持 STRONG |
| WEAK | 升为 STRONG | 保持 WEAK | 清零池密钥，转为未就绪 |

未就绪时，`get_random_bytes()` 将输出缓冲区清零。用户写入的数据只能混入已就绪的池。

## 调用路径

- `getrandom()` 接受 `GRND_NONBLOCK` 和 `GRND_RANDOM`，两者均不改变等待行为。单次读取长度受 `RANDOM_MAX_LEN` 限制。
- `/dev/random` 与 `/dev/urandom` 共用 [devfs 的 random_ops](../../kernel/fs/devfs.c)。两者都通过 `get_random_bytes()` 填充数据。
- x86_64 的 [exec](../../kernel/arch/x86_64/sched/exec.c) 使用 `kernel_random_get_strong()` 准备 `AT_RANDOM`，强熵不可用时返回 `-EAGAIN`。AArch64 的[用户栈构造](../../kernel/arch/aarch64/memory/user_image.c)使用 `get_random_bytes()`。

## 验证

三档熵源测试见 [test_entropy_facade.sh](../../qemutests/test_entropy_facade.sh)。历史实测数据见[测试记录](../archive/random/entropy-facade-test-results.md)。
