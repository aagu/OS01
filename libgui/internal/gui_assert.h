#ifndef _GUI_ASSERT_H
#define _GUI_ASSERT_H

/*
 * gui_assert.h — 原生 libgui 致命断言契约（内部头，不进 sysroot）
 *
 * 不可恢复的内部致命错误（例如 OOM 故障验证或严重不变量破坏）必须立即
 * 调用 _exit(1) 终止进程，绝不允许 while(1) 死循环卡死前台显示所有权：
 * 进程退出后内核自动回收 /dev/gfx0 并恢复 terminal.elf。
 *
 * 注意：GUI_ASSERT_HANDLER 必须自带尾分号，以配合 GUI_ASSERT 宏展开契约
 * （由 qemutests/gui_build_audit.py --assert-config 正/负向编译审计）。
 */

#include <unistd.h>

#define GUI_ASSERT_HANDLER_INCLUDE <unistd.h>
#define GUI_ASSERT_HANDLER do { _exit(1); } while (0);

#define GUI_ASSERT(expr)         \
    do {                         \
        if (!(expr)) {           \
            GUI_ASSERT_HANDLER   \
        }                        \
    } while (0)

#define GUI_ASSERT_MSG(expr, msg)         \
    do {                                  \
        if (!(expr)) {                    \
            (void)(msg);                  \
            GUI_ASSERT_HANDLER            \
        }                                 \
    } while (0)

#define GUI_ASSERT_MALLOC(ptr) GUI_ASSERT((ptr) != (void *)0)

#endif /* _GUI_ASSERT_H */
