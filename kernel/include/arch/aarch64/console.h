#ifndef ARCH_AARCH64_CONSOLE_H
#define ARCH_AARCH64_CONSOLE_H

#include <stdbool.h>

struct boot_context;

bool aarch64_console_uses_rp1_header(const struct boot_context *ctx);
void aarch64_console_detect_mode(const struct boot_context *ctx);
void aarch64_console_diag_tick(void);

#endif /* ARCH_AARCH64_CONSOLE_H */
