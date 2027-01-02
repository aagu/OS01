# `CPUFREQ-S0` Bare-Metal Hardware Verification Checklist

**Scope**: Stage 0 read-only CPU frequency observation (`x86_64` `IA32_APERF`/`IA32_MPERF` + `aarch64` uACPI `_CPC` read-only metadata probe).
**Spec**: `docs/superpowers/specs/2027-01-02-cpufreq-stage0-readonly-design.md`
**Plan**: `docs/superpowers/plans/2027-01-02-cpufreq-stage0-readonly-plan.md`

---

## 1. AMD Ryzen 9 7845HX (`x86_64`, `IA32_APERF`/`IA32_MPERF`)

### Capture Commands
```sh
dmesg | grep -i cpufreq
ls -l /proc/cpufreq
cat /proc/cpufreq
monitor --samples 3
```

Then run a short BusyBox CPU burn loop on one or more cores and capture again:
```sh
sh -c 'while true; do :; done' &
PID=$!
sleep 2
cat /proc/cpufreq
monitor --samples 3
kill $PID
```

### Expected Evidence & Pass Criteria
- [ ] `ls -l /proc/cpufreq` reports `st_size >= bytes_read` (`cat /proc/cpufreq` output size; `stat` is not built into the OS01 BusyBox image).
- [ ] Header reports `Version: 1`, `Backend: x86_aperf`, `TscInvariant: 1`, `Arat: 1`, and `CpuCount` matches active logical CPUs.
- [ ] Idle capture: recently active online CPUs show `state=ok`, `reason=none`, `source=x86_aperf`, `cpc_space=none`, `base_khz > 0` (calibrated TSC base frequency), and live `cur_khz` without spurious `state=read_error` during C-state idle (`cur == prev` retains the last good sample cleanly; a core idle for > 3 s may demote to `state=stale` by design and returns to `ok` on its next active tick).
- [ ] Load capture: `cur_khz` scales visibly upward (boost above `base_khz`) on busy cores.
- [ ] `monitor --samples 3` (TUI) and `pulse` (GUI) display `Freq:` next to `Temp:` (single value or `min-max` range) and per-CPU `FREQ` column with no garbled/truncated units.
- [ ] Zero lockdep warnings, zero `#GP` MSR faults, and zero kernel panics.

---

## 2. Orange Pi 6 Plus (CIX Sky1 / `BiosV1.4`, `aarch64` uACPI `_CPC`)

### Capture Commands
```sh
dmesg | grep -iE "cpufreq|cppc|acpi"
ls -l /proc/cpufreq
cat /proc/cpufreq
monitor --samples 3
```

### Expected Evidence & Pass Criteria
- [ ] `dmesg` shows one `[acpi_cppc]` / `[cpufreq]` diagnostic line per mapped CPU recording `_CPC` revision, `num_entries`, `cpc_space` (`pcc` / `ffh` / `sysmem` / `other`), and `min_khz`/`base_khz`/`max_khz`.
- [ ] `cat /proc/cpufreq` header reports `Version: 1`, `Backend: acpi_cppc`, `TscInvariant: na`, `Arat: na`, and `CpuCount` matches online CPUs.
- [ ] Per-CPU lines report `state=static_meta`, `source=acpi_cppc_meta`, `reason=cpc_pcc_only` (or `cpc_meta_only`), `cur_khz=0`, and expected cluster differentiation across Cortex-A720 vs Cortex-A520 cores (`min_khz`/`base_khz`/`max_khz`).
- [ ] `state=static_meta` does **not** decay to `state=stale` after > 3 seconds.
- [ ] `monitor --samples 3` renders `Freq: -- (cap <max> GHz)` when `max_khz`/`base_khz` is advertised (or `Freq: --` if firmware omits MHz fields).
- [ ] **Zero** PCC shared-memory reads/writes, zero ACPI/EC errors, zero lockdep warnings, and zero kernel panics.
- [ ] Record the captured `cpc_space` (`pcc` vs `ffh` vs `sysmem`) and `_CPC` entry count to inform Stage 1 live frequency read design.
