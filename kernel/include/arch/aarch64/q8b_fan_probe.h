#ifndef ARCH_AARCH64_Q8B_FAN_PROBE_H
#define ARCH_AARCH64_Q8B_FAN_PROBE_H

struct boot_context;

/*
 * Phase 0.5 read-only hardware forensics probe for Radxa Dragon Q8B
 * (Qualcomm SC8280XP) SPMI PMIC Arbiter v5 + PMC8280C LPG ch3 / GPIO_08.
 *
 * Maps SPMI core/cnfg/obsrvr windows during M1 page-table setup only when
 * the Q8B ACPI platform is detected. Never writes to PMIC registers.
 */
int aarch64_q8b_fan_probe_prepare(const struct boot_context *ctx);

#endif /* ARCH_AARCH64_Q8B_FAN_PROBE_H */
