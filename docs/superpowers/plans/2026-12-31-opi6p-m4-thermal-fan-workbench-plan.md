# OPI6P-M4 Implementation Plan

> Date: 2026-12-31  
> Branch: `feat/opi6p-m4-thermal-fan`  
> Design Spec: `docs/superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md` (APPROVED)

## Task Breakdown & Commit Plan

### Commit 1: `docs(opi6plus): add OPI6P-M4 thermal, fan, and workbench design spec and plan`
- `docs/superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md`
- `docs/superpowers/plans/2026-12-31-opi6p-m4-thermal-fan-workbench-plan.md`

### Commit 2: `feat(acpi): add uACPI ThermalZone._TMP backend and late-bind AArch64 thermal`
1. **Create `kernel/include/acpi/acpi_thermal.h`**:
   - Constants: `ACPI_THERMAL_MAX_ZONES (16U)`, `ACPI_THERMAL_MIN_DK (2232ULL)`, `ACPI_THERMAL_MAX_DK (4232ULL)`, `ACPI_THERMAL_MAX_ZONE_ERRORS (5U)`.
   - Pure helper declared unconditionally: `int acpi_thermal_dk_to_mc(uint64_t raw_dk, int32_t *out_temp_mc);`
   - Under `#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)`:
     - `int acpi_thermal_probe(void);`
     - `bool acpi_thermal_available(void);`
     - `size_t acpi_thermal_zone_count(void);`
     - `int acpi_thermal_read_max_mc(int32_t *out_temp_mc);`
     - Under `#ifdef OS01_HOST_TEST`: `void acpi_thermal_reset_for_test(void);`
   - Under `#else`: `static inline` stubs returning `0`, `false`, `0`, `-ENODEV`.
2. **Create `kernel/acpi/acpi_thermal.c`**:
   - Always compile `acpi_thermal_dk_to_mc()`.
   - Under `#ifndef UACPI_BAREBONES_MODE`:
     - Maintain `s_zones[ACPI_THERMAL_MAX_ZONES]` (`uacpi_namespace_node *node`, `char name[5]`, `uint32_t consec_errors`, `bool disabled`), `s_zone_count`, `s_available`.
     - `acpi_thermal_probe()`: walk `uacpi_namespace_root()` with `uacpi_namespace_for_each_child(..., UACPI_OBJECT_THERMAL_ZONE_BIT, UACPI_MAX_DEPTH_ANY, ...)`; for each zone that has a `_TMP` child (`uacpi_namespace_node_find(node, "_TMP", &tmp_node) == UACPI_STATUS_OK`), store `node` and 4-char name. Probe `_TMP` once per zone (recording `consec_errors = 1` on initial failure, never disabling on first failure). If `s_zone_count > 0`, publish `s_available = true`, log zone summary, and call `arch_thermal_on_acpi_ready()`.
     - `acpi_thermal_read_max_mc(int32_t *out_temp_mc)`: check `if (!out_temp_mc) return -EINVAL;` and `if (!s_available) return -ENODEV;`; iterate active (`!disabled`) zones, eval `_TMP` via `uacpi_eval_simple_integer()`, convert via `acpi_thermal_dk_to_mc()`, reset `consec_errors = 0` on success, track max temperature across valid zones; increment `consec_errors` on failure and set `disabled = true` with single `log_warn` upon reaching `ACPI_THERMAL_MAX_ZONE_ERRORS`. Return `0` if >=1 valid, `-EIO` if all disabled, `-EAGAIN` if active zones exist but all failed this round.
   - Under `#else` (`UACPI_BAREBONES_MODE`): stub implementations returning `0`, `false`, `0`, `-ENODEV`.
3. **Update `kernel/include/arch/thermal.h` & `kernel/driver/thermal.c`**:
   - Declare `int arch_thermal_on_acpi_ready(void);` in `kernel/include/arch/thermal.h`.
   - Define weak default `__attribute__((weak)) int arch_thermal_on_acpi_ready(void) { return 0; }` in `kernel/driver/thermal.c`.
4. **Update `kernel/arch/aarch64/cpu/thermal.c`**:
   - Add `AARCH64_THERMAL_BACKEND_ACPI_TZ` to `enum aarch64_thermal_backend`.
   - Add `case AARCH64_THERMAL_BACKEND_ACPI_TZ: return "acpi-tz";` to `thermal_backend_name()`.
   - Use `__atomic_load_n` / `__atomic_store_n` (`__ATOMIC_ACQUIRE` / `__ATOMIC_RELEASE`) for `s_backend` and `s_backend_armed`.
   - Split `arch_thermal_read()` guard: top-level checks `if (!__atomic_load_n(&s_backend_armed, __ATOMIC_ACQUIRE))`; MMIO branches (`BCM2712`, `QCOM_TSENS_V2`) each check `if (!s_mmio_va) return THERMAL_READ_ERROR;`; `AARCH64_THERMAL_BACKEND_ACPI_TZ` calls `acpi_thermal_read_max_mc(&temp_mc)` and maps `0` → `THERMAL_OK`, `-EAGAIN` → `THERMAL_INVALID` (`THERMAL_INVALID_NOT_READY`), other `< 0` → `THERMAL_READ_ERROR` (`THERMAL_INVALID_READING`), with `source = THERMAL_SOURCE_SOC_SENSOR`.
   - Implement strong `arch_thermal_on_acpi_ready()`: if `s_backend_armed` is already true or `!acpi_thermal_available()`, return `0`; otherwise set `s_backend = AARCH64_THERMAL_BACKEND_ACPI_TZ`, `s_backend_armed = true`, call `thermal_publish(0)`, and call `arch_thermal_start_worker()`.
5. **Update `kernel/acpi/acpi_core.c` & `kernel/Makefile`**:
   - Call `acpi_thermal_probe()` in `acpi_aml_init_full()` after `acpi_aml_ready = true`.
   - Add `acpi/acpi_thermal.c` inside `ifneq ($(OS01_HAS_AML),0)` in `kernel/Makefile`.

### Commit 3: `feat(acpi): add ACPI Fan driver with IRQ-safe workqueue bridge and UDM shutdown`
1. **Create `kernel/include/acpi/acpi_fan.h`**:
   - Constants: `ACPI_FAN_MAX_FPS_LEVELS (16U)`.
   - Enum `acpi_fan_mode_t`: `ACPI_FAN_MODE_NONE`, `ACPI_FAN_MODE_FSL`, `ACPI_FAN_MODE_ONOFF`.
   - Pure helper declared unconditionally:
     `uint32_t acpi_fan_map_duty_to_control(uint32_t duty_pct, bool fine_grain, uint32_t step_size, const uint32_t *fps_controls, size_t fps_count);`
   - Under `#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)`:
     - `int acpi_fan_probe(void);`
     - `bool acpi_fan_available(void);`
     - `acpi_fan_mode_t acpi_fan_mode(void);`
     - `void acpi_fan_shutdown(void);`
     - Under `#ifdef OS01_HOST_TEST`: `void acpi_fan_reset_for_test(void);`
   - Under `#else`: `static inline` stubs.
2. **Create `kernel/acpi/acpi_fan.c`**:
   - Always compile `acpi_fan_map_duty_to_control()`.
   - Under `#ifndef UACPI_BAREBONES_MODE`:
     - Probe HIDs `{"PNP0C0B", "INTC1044", "INT3404", NULL}` via `uacpi_find_devices_at(uacpi_namespace_root(), ...)`.
     - Detect `_FSL` (ACPI v4) vs `_ON`+`_OFF` (ACPI v1).
     - Parse `_FIF` safely (`count >= 2` for `[1]` `fine_grain`, `count >= 3` for `[2]` `step_size`), `_FPS` (revision + subpackages with `count >= 5`, integer `[0]`, sorted & deduped up to 16), and `_FST` (`count >= 2`, integer `[1]` for initial `raw`).
     - Initialize `list_init(&st->work_item.node); st->work_item.queued = false;` before `fan_register()`.
     - Register via `fan_register(&cfg, &st->fan_dev)` (`driver_name = "acpi-fan"`, `pwm_max = 100`, `freq_hz = 0`, `default_inverted = false`, `default_watchdog_s = 30`, `failsafe_duty_pct = 100`). Handle `-EEXIST` cleanly with `log_info`.
     - Implement IRQ-safe `acpi_fan_op_set_raw()` (atomic `target_raw` / `target_seq` + `work_scheduled` coalescing onto `ACPI_WQ_NOTIFY`) and `acpi_fan_apply_work()` loop.
     - Under `#ifndef OS01_HOST_TEST`: register lightweight UDM `platform_driver` (`"acpi-fan"`, `.shutdown = acpi_fan_platform_shutdown`) and `platform_device` (`"acpi-fan-0"`, `compatible = "os01,acpi-fan"`) via `platform_driver_register()`, `platform_device_register()`, `bus_bind_device()`.
     - `acpi_fan_shutdown()`: early-return if `!s_acpi_fan.fan_dev`; call `fan_shutdown(s_acpi_fan.fan_dev)` to disarm watchdog and schedule failsafe `raw=100`; then drain pending work synchronously:
       - under `#ifdef OS01_HOST_TEST`: `while (acpi_wq_run_one(ACPI_WQ_NOTIFY)) {}` (avoids deadlocking in single-threaded host tests where `acpi_notify` worker thread is not spawned);
       - under `#else`: `(void)acpi_wq_wait_for_completion();` (blocks until `acpi_notify` worker finishes executing `_FSL(100)` / `_ON` before IRQs are disabled).
   - Under `#else` (`UACPI_BAREBONES_MODE`): stub implementations.
3. **Update `kernel/acpi/acpi_core.c` & `kernel/Makefile`**:
   - Call `acpi_fan_probe()` in `acpi_aml_init_full()` right after `acpi_thermal_probe()`.
   - Add `acpi/acpi_fan.c` inside `ifneq ($(OS01_HAS_AML),0)` in `kernel/Makefile`.

### Commit 4: `feat(fand): add --wait-sec for async ACPI fan readiness`
1. **Update `user/fand/main.c`**:
   - Add `--wait-sec <0..60>` CLI option (default `0`).
   - Move `sigaction(SIGTERM, ...)` and `sigaction(SIGINT, ...)` registration *before* `open(fan_dev_path, O_RDWR)` and the wait loop.
   - When `open()` fails with `ENOENT`, `wait_sec > 0`, `!oneshot`, and `!g_stop`, sleep `250ms` (interruptible by signal) and retry until deadline; on timeout exit `0`.
2. **Update `config/inittab.aarch64`**:
   - Change `fand:once:/bin/fand` to `fand:once:/bin/fand --wait-sec 5`.

### Commit 5: `test(acpi): add host unit tests for ACPI ThermalZone and ACPI Fan`
1. **Create `hosttests/cases/test_acpi_thermal_fan.c`**:
   - `@os01-test` header with `link: acpi-thermal-fan`, `scenarios: acpi.thermal_fan`.
   - Provides host stubs for:
     - uACPI OSL callbacks + synthetic RSDP/XSDT/FADT/DSDT table loader (same pattern as `test_uacpi_aml_eval.c`);
     - `devfs_register_publisher`, `timer_init`/`timer_mod`/`timer_del_sync`, `log_*` (same pattern as `test_fan_suite.c`);
     - `arch_thermal_on_acpi_ready()` callback counter;
     - lightweight host `acpi_wq_schedule()` / `acpi_wq_run_one()` queue harness (tracks enqueue counts, asserts no double-enqueue, lets tests step coalesced work deterministically).
   - Test cases:
     1. `test_dk_to_mc_conversion`: valid dK values, boundaries (`2232`, `2732`, `3202`, `4232`), out-of-range (`0`, `2231`, `4233`, `0xFFFFFFFF`), NULL pointer, and `acpi_thermal_read_max_mc(NULL)`.
     2. `test_acpi_thermal_multi_zone_and_fault_isolation`: synthetic DSDT with 3 `ThermalZone`s (normal `3182 dK`, hotter `3352 dK`, and faulty `0 dK`), verify max aggregation (`62000 mC`), `arch_thermal_on_acpi_ready()` invoked once, and fault isolation after 5 consecutive errors without affecting healthy zones.
     3. `test_fan_duty_mapping`: fine-grain (`step_size = 0/1/5`), discrete `_FPS` table (`{0, 25, 50, 75, 100}`), clamping `>100`, no-`_FPS` fallback.
     4. `test_acpi_fan_v4_fsl_and_coalescing`: synthetic DSDT with `PNP0C0B` (`_FIF`, `_FPS`, `_FSL`, `_FST`), verify initial `_FST` read, rapid `fan_write` coalescing via `acpi_wq_run_one(ACPI_WQ_NOTIFY)` (multiple writes coalesce into single queued work item and converge to final duty), and `acpi_fan_shutdown()` synchronously driving `_FSL(100)`.
     5. `test_acpi_fan_v1_onoff_fallback`: synthetic DSDT with `PNP0C0B` (`_ON`, `_OFF` only), verify `0%` → `_OFF` and `>0%` → `_ON`.
2. **Update `hosttests/mk/drivers.mk`**:
   - Define `ACPI_THERMAL_FAN_HOST_CFLAGS := $(FAN_CORE_HOST_CFLAGS) -DOS01_HAS_AML=1 -DUACPI_OVERRIDE_CONFIG -Wno-unused-parameter -I$(TESTS_DIR)/thirdpart/uacpi/include -I$(TESTS_DIR)/config/uacpi`.
   - Build `$(TEST_BLD)/acpi_thermal_host.o` and `$(TEST_BLD)/acpi_fan_host.o` with `$(ACPI_THERMAL_FAN_HOST_CFLAGS)`.
   - Define `LINK_CFLAGS_acpi-thermal-fan = $(ACPI_THERMAL_FAN_HOST_CFLAGS)` and:
     ```makefile
     LINK_GROUP_acpi-thermal-fan := \
         $(UACPI_FULL_OBJS) \
         $(TEST_BLD)/uacpi_bb_iova.o \
         $(TEST_BLD)/fan_core_production.o \
         $(TEST_BLD)/acpi_thermal_host.o \
         $(TEST_BLD)/acpi_fan_host.o
     ```
3. **Update `config/test-scenarios.json` & regenerate `config/test-catalog.json`**:
   - Add scenario `acpi.thermal_fan` to `config/test-scenarios.json` before running `python3 tools/tests/scan_tests.py --write` to update `config/test-catalog.json` (and verify with `check-test-catalog`).

### Commit 6: `docs(opi6plus): add M4 hardware validation checklist and update roadmap`
1. **Create `docs/superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md`**:
   - Step-by-step physical hardware verification guide for Orange Pi 6 Plus covering:
     - `/proc/thermal` & `/bin/monitor` (TUI + GUI)
     - `/dev/fan0` & `/bin/fand` manual + automatic curve verification
     - GUI Workbench (`wm` + `wm_shell` + `terminal` + `monitor`)
     - 5-stage graceful shutdown (`poweroff` / `reboot`) + PSCI SMC + fan failsafe verification
2. **Update `docs/roadmap.md`**:
   - Mark `OPI6P-M4` implementation and host/QEMU verification complete, pending physical board sign-off.

## Verification Gates
1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog`
3. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_acpi_thermal_fan test_aarch64_thermal_suite test_fan_suite test_thermal_suite test_uacpi_aml_eval"`
4. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin`
5. `for p in qemu-virt rpi5 dragon-q8b opi6plus; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel BOOTAA64.EFI; done`
6. Build `user/fand` on `x86_64-clang` and `aarch64-clang` + run `tools/tests/audit_user_pie.py`
7. Headless QEMU `aarch64` UEFI+ACPI boot smoke (`-M virt,gic-version=3,acpi=on`)
