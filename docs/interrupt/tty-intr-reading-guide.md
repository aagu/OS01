# 中断与终端输入源码导读

先分清控制台的 `/dev/tty` 和图形终端内 ash 使用的 PTY。两条路径的输入来源和信号接收者不同。

## 控制台输入

1. 对照[中断处理](interrupt.md)读架构入口。键盘和串口各有自己的驱动，入口见 [keyboard.c](../../kernel/driver/keyboard.c) 和 [serial_core.c](../../kernel/driver/serial_core.c)。
2. 在 [tty.c](../../kernel/tty/tty.c) 中跟踪 `tty_push_input()`、`tty_read()` 和等待者唤醒。规范模式的行编辑见 [canon.c](../../kernel/tty/canon.c)。
3. 输出方向从 `tty_write()` 进入 [console.c](../../kernel/tty/console.c)。注意当前控制台的后端选择。

## 图形终端与 PTY

1. 从 [terminal.c](../../user/terminal/terminal.c) 和 [terminal_wm.c](../../user/terminal/terminal_wm.c) 读键盘事件、PTY 主端和 shell 启动路径。
2. 在 [pty.c](../../kernel/tty/pty.c) 中跟踪 `ptmx_open()`、`ptsN_open()` 和主从端的 ioctl。ash 使用从端作为标准输入输出。
3. 排查 Ctrl-C 时查看前台进程组、终端的 `SIGINT` 设置和 shell 启动前的信号处理。[信号投递](../signal/signal.md)说明用户态返回路径。

## 自测问题

1. x86_64 和 AArch64 的外部中断分别从哪里进入公共分派层？
2. Ctrl-C 从键盘中断到 shell 收到 SIGINT，经过几层？哪一层查前台进程组？
3. 中断返回时，哪些条件会触发重新调度或信号投递？
