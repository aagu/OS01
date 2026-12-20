# OS01 `bugreport` Phase 1 Implementation Plan

- **Date:** 2026-12-20
- **Status:** Approved (Rev 2 — subagent reviewed)
- **Design Spec:** `docs/superpowers/specs/2026-12-20-bugreport-design.md` (Approved Rev 2)
- **Baseline:** `2b66f2c` (`master`)
- **Architectures:** `x86_64-clang`, `aarch64-clang`

---

## Overview & Delivery Sequence

Implementation is divided into 5 cohesive, independently verifiable phases (matching logical commit boundaries):

1. **Phase 1 — Kernel `klog_ring` + `/proc/dmesg` + Host Unit Tests**
2. **Phase 2 — Minimal LAN Receiver (`tools/bugreport_server/server.py`) + Server Unit Tests**
3. **Phase 3 — Userland `user/bugreport` Client + Pure-Logic Host Unit Tests**
4. **Phase 4 — `ospkg v2` Native Package Integration & Image-Set Wiring**
5. **Phase 5 — Dual-Arch Build, Audits, Host Tests & Headless QEMU End-to-End Verification**

---

## Phase 1: Kernel `klog_ring` & `/proc/dmesg`

### Files to Create
- `kernel/include/log/klog_ring.h`
- `kernel/log/klog_ring.c`
- `hosttests/cases/test_klog_ring.c`

### Files to Modify
- `kernel/log/log.c`
- `kernel/core/printk.c`
- `kernel/include/fs/procfs.h`
- `kernel/fs/procfs.c`
- `kernel/fs/procfs_snap.c`
- `kernel/Makefile`
- `kernel/sanitizer-exclude.mk`
- `hosttests/mk/libc.mk` (link `klog_ring.o` into `LINK_GROUP_aarch64-color-printk-abi` which compiles `kernel/core/printk.c`)
- `hosttests/mk/sched.mk` (link `klog_ring.o` into `test_boot_failure_log.elf` which compiles `kernel/log/log.c`)
- `hosttests/mk/monitor.mk` (link `klog_ring.o` into `LINK_GROUP_procfs-suite` which compiles `kernel/fs/procfs_snap.c`)
- `hosttests/mk/fs.mk` (define `klog_ring_production.o` and `LINK_GROUP_klog-ring` for `test_klog_ring.c`)
- `config/test-scenarios.json` (hand-maintained scenario entries; `config/test-catalog.json` and `mk/generated/test-link-rules.mk` are regenerated via `make regen-test-catalog`)

### Concrete Steps
1. **Implement static `.bss` ring buffer (`kernel/include/log/klog_ring.h`, `kernel/log/klog_ring.c`):**
   - Define `KLOG_RING_SIZE` (default `65536u`, `_Static_assert` power-of-two).
   - Store `static char g_klog_buf[KLOG_RING_SIZE];`, `static uint64_t g_klog_write_seq = 0;`, `static spinlock_T g_klog_lock = SPINLOCK_INIT;`.
   - Implement leaf-locked `void klog_ring_append(const char *data, size_t len)`:
     - Guard `!data || len == 0`.
     - If `len >= KLOG_RING_SIZE`, advance `data` to trailing `KLOG_RING_SIZE` bytes while adding the full `len` to `g_klog_write_seq`.
     - Otherwise perform 1–2 contiguous `memcpy` slices around `g_klog_write_seq & (KLOG_RING_SIZE - 1u)`.
   - Implement O(1)-state reader helpers:
     - `struct klog_reader { uint64_t next_seq; uint64_t end_seq; };`
     - `void klog_reader_init(struct klog_reader *r)` — snapshots `cur = g_klog_write_seq` under `g_klog_lock`, sets `end_seq = cur`, `next_seq = (cur > KLOG_RING_SIZE) ? (cur - KLOG_RING_SIZE) : 0`.
     - `int64_t klog_reader_read(struct klog_reader *r, char *out, size_t size)` — caps per-call copy at `4096` bytes, handles wrap-around in 1–2 `memcpy`s under `g_klog_lock`, detects overrun (`g_klog_write_seq - r->next_seq > KLOG_RING_SIZE`) and formats `"[klog: %llu bytes dropped]\n"` using a 64-byte stack buffer, returns `0` when `r->next_seq >= r->end_seq` or `size == 0`.
   - Under `OS01_HOST_TEST`, expose `void klog_ring_reset_for_test(void)` to isolate unit test cases.
2. **Hook existing kernel log sinks without altering serial/framebuffer behavior:**
   - `kernel/log/log.c` (`_log_writev`): after `vsnprintf` and length clamping, if `len > 0`, call `klog_ring_append(log_buf, (size_t)len);`, then execute existing `LOG_TARGET_SERIAL` and `LOG_TARGET_FB` paths unchanged.
   - `kernel/core/printk.c`:
     - `color_printk()`: after `vsprintf`, `if (i > 0) klog_ring_append(buf_color, (size_t)i);` (still under `Pos.lock`; safe because `g_klog_lock` is strictly a leaf lock).
     - `serial_printk()`: after `vsprintf`, `if (i > 0) klog_ring_append(buf_serial, (size_t)i);` (under `serial_lock`; leaf lock safe).
3. **Wire `/proc/dmesg` into `procfs`:**
   - `kernel/include/fs/procfs.h`: add `#define PROCFS_TYPE_DMESG 17`.
   - `kernel/fs/procfs.c`:
     - In `procfs_readdir()`: add `case 10:` emitting `"dmesg"` (`VFS_FILE`), and update `return procfs_readdir_tasks(index, entry, 10);` to `return procfs_readdir_tasks(index, entry, 11);`.
     - In `procfs_iop_lookup()`: match `"dmesg"` -> `PROCFS_TYPE_DMESG`, `VFS_FILE`, `0444`.
   - `kernel/fs/procfs_snap.c`:
     - In `procfs_open_file()`: dispatch `PROCFS_TYPE_DMESG` -> `kmalloc(sizeof(struct klog_reader))` + `klog_reader_init(r)` -> store in `f->fs_private`.
     - In `procfs_read_file()`: dispatch `PROCFS_TYPE_DMESG` -> `klog_reader_read((struct klog_reader *)f->fs_private, (char *)buffer, (size_t)size)`.
     - In `procfs_release_file()`: `kfree(f->fs_private); f->fs_private = NULL;` works uniformly for both `struct procfs_snapshot` and `struct klog_reader`.
4. **Kernel build, sanitizer & existing hosttest link-group wiring:**
   - Add `log/klog_ring.c` to `NEUTRAL_KERNEL_C_SOURCES` in `kernel/Makefile` (next to `log/log.c`).
   - Add `log/klog_ring.c` to `SAN_EARLY_STACK_LIST` in `kernel/sanitizer-exclude.mk`.
   - Compile `kernel/log/klog_ring.c` as a hosttest object (`klog_ring_production.o`) and add it to all three existing hosttest link groups that compile the modified production TUs:
     - `hosttests/mk/libc.mk` (`LINK_GROUP_aarch64-color-printk-abi`, compiles `kernel/core/printk.c`)
     - `hosttests/mk/sched.mk` (`test_boot_failure_log.elf`, compiles `kernel/log/log.c`)
     - `hosttests/mk/monitor.mk` (`LINK_GROUP_procfs-suite`, compiles `kernel/fs/procfs_snap.c`)
5. **Host unit tests (`hosttests/cases/test_klog_ring.c`):**
   - Include `@os01-test` header metadata (`id: test_klog_ring`, `layer: host`, `subsystem: log`, `timing: strict`, `tier: pr`, `isolation: none`, `link: klog-ring`, `framework: none`, `scenarios: log.klog_ring.host`).
   - Add `log.klog_ring.host` to `config/test-scenarios.json` and run `make regen-test-catalog` to regenerate `config/test-catalog.json` and `mk/generated/test-link-rules.mk`.
   - Test cases: empty ring EOF; basic append + chunked reads; wrap-around across boundary; oversized single write (`len > KLOG_RING_SIZE`); reader overrun (`dropped` notice injection); open-time `end_seq` cap (subsequent appends do not prevent EOF).

### Phase 1 Gate
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang regen-test-catalog check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_klog_ring test_procfs_suite test_aarch64_color_printk_abi test_boot_failure_log"
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel.bin
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel
```

---

## Phase 2: Minimal LAN Receiver (`tools/bugreport_server/`)

### Files to Create
- `tools/bugreport_server/server.py`
- `tools/bugreport_server/test_server.py`

### Concrete Steps
1. **Implement `tools/bugreport_server/server.py` (Python 3 stdlib only, no Web UI, no DB/index):**
   - Subclass `http.server.ThreadingHTTPServer` (`daemon_threads = True`, `allow_reuse_address = True`).
   - In `BaseHTTPRequestHandler.setup()`, call `self.connection.settimeout(self.server.socket_timeout)` (default `30` s).
   - `GET /healthz` → `200 OK` + `{"ok": true}\n`.
   - `POST /api/v1/reports`:
     - Optional token check (`X-Bugreport-Token` via `hmac.compare_digest`); mismatch → `401`.
     - Strict `Content-Length` parsing: missing → `411`, invalid/`<= 0` → `400`, `> max_bytes` → `413`.
     - Sanitize `X-Bugreport-Filename` (`os.path.basename`, regex replace `[^A-Za-z0-9._-]` with `_`, strip leading dots, max 96 chars, fallback `bugreport.tar.gz`).
     - Prefix `<YYYYMMDD-HHMMSS>_<client_ip>_<safe_name>` (with monotonic suffix if file already exists).
     - Stream in 64 KiB chunks into `.part` file inside `--out-dir`; handle `socket.timeout` → `408` and premature EOF → `400` (unlinking `.part`).
     - Validate gzip magic (`b"\x1f\x8b"`) when `Content-Type` starts with `application/gzip`; mismatch → unlink `.part` and return `400`.
     - `f.flush(); os.fsync(f.fileno()); os.replace(part_path, final_path)`.
     - Respond `201 Created` with `{"ok": true, "saved_as": "<name>", "bytes": <n>}\n` and log one line to stdout.
   - Startup banner reminds user this is an unencrypted LAN-only HTTP server.
2. **Implement `tools/bugreport_server/test_server.py` (`unittest`):**
   - Spin up server on `127.0.0.1:0` (ephemeral port) writing to `tempfile.TemporaryDirectory()`.
   - Verify: `GET /healthz`, valid gzip upload + disk contents match, `401` wrong token, `411` missing `Content-Length`, `400` zero/truncated/bad-gzip payload, `413` oversized payload, path-traversal filename (`../../etc/passwd`) stripped safely inside `out_dir`, concurrent slow upload does not block `/healthz`.

### Phase 2 Gate
```bash
python3 -m unittest discover -s tools/bugreport_server -p 'test_*.py' -v
```

---

## Phase 3: Userland `user/bugreport` Client

### Files to Create
- `user/bugreport/app.mk`
- `user/bugreport/bugreport.h`
- `user/bugreport/main.c`
- `user/bugreport/config.c`
- `user/bugreport/collect.c`
- `user/bugreport/tar.c`
- `user/bugreport/http.c`
- `hosttests/cases/test_bugreport_logic.c`

### Files to Modify
- `hosttests/mk/common.mk` (or `hosttests/mk/fs.mk`: add `LINK_GROUP_bugreport-logic` compiling `user/bugreport/config.c` and `user/bugreport/tar.c` with `-DOS01_HOST_TEST`)
- `config/test-scenarios.json` (plus `make regen-test-catalog` for `config/test-catalog.json` & `mk/generated/test-link-rules.mk`)

### Concrete Steps
1. **`user/bugreport/app.mk`:**
   ```makefile
   APP_SOURCES := main.c config.c collect.c tar.c http.c
   APP_CFLAGS := -I.
   APP_LDLIBS := $(USER_RUNTIME_ARCHIVE)
   ```
   (Automatically discovered by `user/apps.mk` into `USER_PROGRAMS` for both `x86_64-clang` and `aarch64-clang`.)
2. **`config.c` (host-testable pure logic):**
   - Parse `/etc/bugreport.conf` (`server=`, `token=`, `timeout=`, ignoring `#` comments and blank lines).
   - Parse `http://<ipv4>[:<port>][/<prefix>]` URL into `{host, port, path}`; reject non-`http://` schemes and out-of-range ports (`1..65535`).
3. **`collect.c`:**
   - Create staging directory `/tmp/bugreport-<pid>-<ts>/` with subdirectories `kernel/`, `proc/`, `proc/pids/`, `cmd/`, `etc/`.
   - Use a single static/heap 4 KiB I/O buffer (never large stack arrays).
   - Collect `/proc/dmesg` (cap 128 KiB), static `/proc/*` files (`meminfo`, `stat`, `thermal`, `netstat`, `devices`, `platform`, `boot_id`, `block`, `mounts`), `statfs("/")` formatted to `proc/statfs.txt`.
   - Enumerate numeric `/proc/<pid>` directories: copy `status`, `maps` (64 KiB cap), and enumerate `/proc/<pid>/fd/` reading each `PROCFS_TYPE_FD_ENTRY` child into `<fd> -> <target>\n`. Treat transient `ENOENT` on vanished PIDs as `"skipped"`.
   - Run probe commands (`/bin/lspci`, `/bin/lsusb`, `/bin/lsblk`, `/bin/ipaddr`, `/bin/ospkg list`) via `pipe()` + `fork()` + `execv()`, draining `O_NONBLOCK` stdout+stderr with `poll()` against a 5 s `CLOCK_MONOTONIC` deadline (`kill(pid, SIGKILL)` + `waitpid()` on timeout; 64 KiB output cap).
   - Copy whitelisted `/etc/inittab` and `/etc/profile` only.
   - Write `manifest.json` with proper JSON string escaping, system identity (`uname()`, `/proc/platform`, `/proc/boot_id`), `--note`, compression mode, and per-item `{path, status, bytes, duration_ms, error}`.
4. **`tar.c` (header encoder host-testable):**
   - Implement POSIX `ustar` 512-byte header formatter (`bugreport_tar_format_header`) and checksum calculation.
   - Stream staged tree recursively in deterministic sorted order into `/bin/gzip -c` via `pipe()` + `fork()` + `execv()`, handling `EPIPE` cleanly (with `signal(SIGPIPE, SIG_IGN)` installed in `main.c`).
   - On `/bin/gzip` `ENOENT`, fall back to writing uncompressed `.tar` directly and update archive path/compression metadata.
   - Recursively delete staging directory after archive creation.
5. **`http.c`:**
   - Open `AF_INET` `SOCK_STREAM`, set `O_NONBLOCK`, and drive non-blocking `connect()` with `poll()` (`POLLOUT | POLLERR | POLLHUP`) against a `CLOCK_MONOTONIC` deadline. Note: OS01 `libc/include/sys/socket.h` does not define `SO_ERROR` and `kernel/net/socket.c:do_getsockopt()` is a no-op stub, so do **not** call `getsockopt(SO_ERROR)`; instead reject `POLLERR`/`POLLHUP` immediately and surface any delayed connect failure on the first `send()`/`recv()`.
   - Send HTTP/1.1 `POST /api/v1/reports` headers (`Host`, `User-Agent`, `Content-Type`, `Content-Length`, `X-Bugreport-Filename`, optional `X-Bugreport-Token`, `Connection: close`), then stream archive file in 4 KiB chunks via `poll(POLLOUT)` + `send()`.
   - Read response via `poll(POLLIN)` + `recv()`, parse HTTP status code (`200`/`201` = success), print concise summary.
   - Preserve local archive on failure or when `--out` / `--no-upload` is specified.
6. **Host unit tests (`hosttests/cases/test_bugreport_logic.c`):**
   - Include `@os01-test` header metadata (`id: test_bugreport_logic`, `layer: host`, `subsystem: userland`, `timing: strict`, `tier: pr`, `isolation: none`, `link: bugreport-logic`, `framework: none`, `scenarios: userland.bugreport.host`).
   - Add `userland.bugreport.host` to `config/test-scenarios.json` and run `make regen-test-catalog`.
   - Test `config.c` (`.conf` parsing, URL validation, edge cases), `tar.c` (`ustar` header checksum, octal encoding, 512 B padding), and JSON string escaping.

### Phase 3 Gate
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang regen-test-catalog check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_bugreport_logic
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang user
```

---

## Phase 4: `ospkg v2` Native Package Integration

### Files to Create
- `config/bugreport.conf`
- `config/packages/bugreport/recipe.json`

### Files to Modify
- `mk/components/packages.mk` (add `$(OS01_ROOT)/config/bugreport.conf` to `PKG_NATIVE_SOURCE_FILES`)
- `config/image-sets/compat.json` (add `"bugreport"` to `roots`)
- `config/image-sets/dev.json` and `config/image-sets/ssh.json` (add `"bugreport"` to `roots`; leave `config/image-sets/base.json` untouched to preserve `base` budget)

### Concrete Steps
1. Create `config/bugreport.conf` with commented LAN defaults (`# server=...`, `# token=`, `# timeout=15`).
2. Create `config/packages/bugreport/recipe.json` matching `tools/pkg/native.py` / `tools/pkg/v2.py` schema (`depends: ["libc", "busybox"]`, `config_files: ["/etc/bugreport.conf"]`, `files: [/bin/bugreport, /etc/bugreport.conf]`).
3. Append `$(OS01_ROOT)/config/bugreport.conf` to `PKG_NATIVE_SOURCE_FILES` in `mk/components/packages.mk`.
4. Add `"bugreport"` to `compat.json`, `dev.json`, and `ssh.json` (keeping `base.json` strictly unchanged).

### Phase 4 Gate
```bash
python3 - << 'EOF'
from pathlib import Path
from tools.pkg.native import load_native_recipes, load_external_config
recipes = load_native_recipes(Path("config/packages"))
assert "bugreport" in recipes, "bugreport recipe missing"
load_external_config(Path("config/packages/external.json"))
print("OK:", recipes["bugreport"]["name"], recipes["bugreport"]["version"])
EOF
python3 tools/pkg/native.py prereqs --recipes-dir config/packages --external-config config/packages/external.json --set-dir config/image-sets --set compat --arch x86_64 --artifact-dir build/x86_64-clang/user --sysroot build/x86_64-clang/sysroot --source-root . --build-dir build/x86_64-clang
python3 tools/pkg/native.py prereqs --recipes-dir config/packages --external-config config/packages/external.json --set-dir config/image-sets --set compat --arch aarch64 --artifact-dir build/aarch64-clang/user --sysroot build/aarch64-clang/sysroot --source-root . --build-dir build/aarch64-clang
python3 -m unittest discover -s tools/tests -p 'test_*pkg*.py' -v
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang IMAGE_SET=base check-image-budget
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang IMAGE_SET=base check-image-budget
```

---

## Phase 5: Dual-Arch Verification, Audits & Headless QEMU E2E

### Concrete Steps
1. **API, Catalog, PIE Audit & Host Tests:**
   ```bash
   python3 scripts/audit_libc_api.py --audit
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
   ```
2. **Dual-Arch Kernel, UEFI, Userland & PIE Audit Builds:**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi user test-user-pie
   for p in qemu-virt rpi5 dragon-q8b; do
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p build/aarch64-clang/uefi/BOOTAA64.EFI
   done
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib user test-user-pie
   ```
3. **Headless QEMU E2E (x86_64 & aarch64):**
   - Start `python3 tools/bugreport_server/server.py --host 127.0.0.1 --port <ephemeral> --out-dir /tmp/br_e2e --token testtok` on host.
   - Boot OS01 image built with `IMAGE_SET=compat` (or `IMAGE_SET=base EXTRA_PKGS=bugreport`) in headless QEMU (`-netdev user,id=net0`).
   - Run inside guest:
     1. `/bin/bugreport --no-upload --out /tmp/local.tar.gz --note local-check` → exit `0`, verify `/tmp/local.tar.gz` exists and has gzip magic.
     2. `/bin/bugreport --server http://10.0.2.2:<port> --token testtok --note qemu-e2e` → exit `0`, HTTP `201`.
   - Verify on host:
     - Exactly one `.tar.gz` saved in `/tmp/br_e2e/` (zero leftover `.part` files).
     - `tar -tzf` succeeds and includes `manifest.json`, `kernel/dmesg.txt` (non-empty boot log), `proc/meminfo.txt`, `proc/stat.txt`, `proc/netstat.txt`, `proc/pids/*/status.txt`, and `cmd/ospkg_list.txt`.
     - Parse `manifest.json` and assert `schema_version == 1`, `note == "qemu-e2e"`, `compression == "gzip"`.
   - Verify `ospkg` runtime install path on `IMAGE_SET=base`: serve local v2 repo, run `ospkg install bugreport`, confirm `/bin/bugreport` and `/etc/bugreport.conf` are installed and runnable.

---

## Risks & Mitigations

| Risk | Mitigation |
| :--- | :--- |
| Early-boot stack overflow or sanitizer instrumentation failure in `klog_ring.c` | Static `.bss` buffer, scalar-only locals, add `log/klog_ring.c` to `SAN_EARLY_STACK_LIST` |
| `CONFIG_KERNEL_LOCKDEP` false-positive or AB-BA lock cycle | `g_klog_lock` is strictly a leaf lock (`spin_lock_irqsave`), never calls out; verified by `KERNEL_LOCKDEP=1` build + boot selftest |
| Existing hosttests fail to link after hooking `printk.c`, `log.c`, `procfs_snap.c` | Link `klog_ring_production.o` into `hosttests/mk/{libc,sched,monitor}.mk` and gate on `test_aarch64_color_printk_abi`, `test_boot_failure_log`, `test_procfs_suite` |
| `procfs_readdir` index collision hiding first PID | Bump `procfs_readdir_tasks(..., 10)` -> `11` and verify via `test_procfs_suite` |
| Missing `SO_ERROR` in OS01 `libc` / no-op `do_getsockopt()` | Rely on `poll(POLLOUT|POLLERR|POLLHUP)` + first `send()`/`recv()` error handling instead of `getsockopt(SO_ERROR)` |
| Slow/hung probe command blocking collection | Per-command 5 s `CLOCK_MONOTONIC` deadline with `SIGKILL` + `waitpid` |
| `base` image-budget regression from adding `bugreport` | Keep `bugreport` out of `base.json`; include in `compat`/`dev`/`ssh` and support `ospkg install bugreport` |
