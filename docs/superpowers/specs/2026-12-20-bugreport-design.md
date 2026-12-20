# OS01 `bugreport` Diagnostic Collector & LAN Receiver Design (Phase 1)

- **Date:** 2026-12-20
- **Status:** Approved (Rev 2 — subagent reviewed)
- **Baseline:** `2b66f2c` (`master`)
- **Architectures:** `x86_64-clang` and `aarch64-clang`
- **Scope:** Phase 1 — kernel log ring buffer (`/proc/dmesg`), OS01 userland `bugreport` client packaged via `ospkg v2`, and minimal LAN HTTP receiver (`tools/bugreport_server/server.py`).

---

## 1. Goals & Non-Goals

### Goals
1. **Kernel log retention from earliest boot (`klog_ring` + `/proc/dmesg`):**
   - Retain kernel logs emitted via `kernel/log/log.c` (`_log_writev`) and `kernel/core/printk.c` (`serial_printk`, `color_printk`) in a static `.bss` ring buffer without replacing or altering existing serial/framebuffer outputs.
   - Respect early-boot memory constraints: zero heap (`kmalloc`/PMM) allocations during boot, zero large stack frames on either write or read paths, and O(1) memory per open `/proc/dmesg` descriptor.
   - Maintain strict lock ordering compatible with `CONFIG_KERNEL_LOCKDEP`.
2. **Fault-isolated diagnostic collection (`user/bugreport`):**
   - Collect a reproducible snapshot of kernel logs, `/proc` runtime state, per-process state, hardware/network/storage probe outputs, whitelisted `/etc` configs, and `ospkg` installed package state.
   - Package and compress the snapshot into a standard `.tar.gz` archive using a streaming `ustar` tar writer piped into OS01's existing BusyBox `/bin/gzip` (with graceful `.tar` fallback if `/bin/gzip` is unavailable).
   - Upload the archive over LAN via HTTP/1.1 `POST /api/v1/reports` using OS01 POSIX non-blocking TCP sockets (`O_NONBLOCK` + `poll`), while supporting local-only capture (`--out` / `--no-upload`) and preserving the local bundle on upload failure.
3. **First-class `ospkg v2` packaging:**
   - Package `bugreport` as an independent native `ospkg v2` package (`config/packages/bugreport/recipe.json`) with `/bin/bugreport` and `/etc/bugreport.conf` (declared in `config_files` so upgrades preserve user configuration), installable via `ospkg install bugreport` and selectable via image sets / `EXTRA_PKGS=bugreport` without breaking `base` image-budget gates.
4. **Minimal LAN receiver (`tools/bugreport_server/server.py`):**
   - Zero-dependency Python 3 standard library HTTP server (`ThreadingHTTPServer`) that receives diagnostic archives over LAN, validates size/token/filename safety, atomically stores files to disk, and provides a `/healthz` probe.
   - Explicitly no Web UI and no database/index layer in Phase 1.

### Non-Goals (Phase 1)
- Public internet exposure, TLS/HTTPS transport, or multi-tenant authentication.
- Web browsing UI, search index, or SQLite metadata store on the server.
- Full process core dumps, raw RAM dumps, or GUI framebuffer screenshots.
- Collecting secrets or private user data (e.g., `/etc/dropbear/*`, private keys, arbitrary `/home` files).

---

## 2. Architecture Overview

```text
+---------------------------------------------------------------+
| OS01 Kernel (x86_64 & aarch64)                                |
|  _log_writev() / serial_printk() / color_printk()             |
|     ├──> existing serial & framebuffer sinks (unchanged)      |
|     └──> klog_ring_append() ──> static .bss ring (64 KiB)     |
|                                        ▲                      |
|  /proc/dmesg (procfs open/read/release)┘ (O(1) cursor reader) |
+---------------------------------------------------------------+
                                         │
+---------------------------------------------------------------+
| OS01 Userland: /bin/bugreport (ospkg package: bugreport)      |
|  1. Load /etc/bugreport.conf + CLI flags                      |
|  2. Collect /proc/dmesg, /proc/*, /proc/<pid>/*, cmds, /etc/* |
|  3. Stream POSIX ustar tar -> pipe -> /bin/gzip -c -> .tar.gz |
|  4. HTTP/1.1 POST /api/v1/reports (O_NONBLOCK + poll timeout) |
+---------------------------------------------------------------+
                                         │ LAN (IPv4 TCP)
                                         ▼
+---------------------------------------------------------------+
| Host / LAN Server: tools/bugreport_server/server.py           |
|  POST /api/v1/reports -> validate -> .part -> atomic rename   |
|  GET  /healthz        -> 200 OK                               |
+---------------------------------------------------------------+
```

---

## 3. Kernel Design: `klog_ring` & `/proc/dmesg`

### 3.1 Static Ring Buffer (`kernel/log/klog_ring.c`, `kernel/include/log/klog_ring.h`)
- **Storage:**
  ```c
  #ifndef KLOG_RING_SIZE
  #define KLOG_RING_SIZE (64u * 1024u) /* must be a power of 2 */
  #endif
  _Static_assert((KLOG_RING_SIZE & (KLOG_RING_SIZE - 1u)) == 0u,
                 "KLOG_RING_SIZE must be a power of 2");
  ```
  - `static char g_klog_buf[KLOG_RING_SIZE];` in `.bss` (zero-initialized before `kmain` / early arch init).
  - `static uint64_t g_klog_write_seq = 0;` — monotonic total bytes written since boot.
  - `static spinlock_T g_klog_lock = SPINLOCK_INIT;` — dedicated leaf spinlock (using arch-portable `SPINLOCK_INIT` from `kernel/include/arch/{x86_64,aarch64}/spinlock.h`).
- **Early-Boot Safety:**
  - Zero dynamic memory allocation (`kmalloc` / `pmm` not touched).
  - Zero large stack objects (`klog_ring_append` uses only scalar locals; `klog_ring_read` copies directly into the caller's destination buffer).
  - Safe to call before MMU/PMM/slab initialization as long as `.bss` is mapped and zeroed (same precondition as existing `static char log_buf[1024]` in `kernel/log/log.c`).
- **Locking & Lockdep Discipline:**
  - `g_klog_lock` is strictly a **leaf lock** acquired with `spin_lock_irqsave(&g_klog_lock)` and released with `spin_unlock_irqrestore(&g_klog_lock, flags)`.
  - Inside `g_klog_lock`, only pure memory copy (`memcpy`) and integer arithmetic occur — no `printk`, no `kmalloc`, no VFS, no `serial_lock`, no `Pos.lock`.
  - Calling `klog_ring_append()` while holding `log_lock` (in `_log_writev`), `serial_lock` (in `serial_printk`), or `Pos.lock` (in `color_printk`) therefore forms a strict DAG with zero AB-BA deadlock risk and passes `CONFIG_KERNEL_LOCKDEP` (and `kernel/sync/lockdep.c` already releases `g_lockdep_raw_lock` before calling `emit_violation()` -> `serial_printk()`).
- **Write Semantics (`void klog_ring_append(const char *data, size_t len)`):**
  - If `!data || len == 0`, return immediately.
  - If `len >= KLOG_RING_SIZE`, advance `data += (len - KLOG_RING_SIZE)`, `len = KLOG_RING_SIZE`, and account for the skipped prefix in `g_klog_write_seq` so `write_seq` stays monotonic and only the trailing `KLOG_RING_SIZE` bytes are stored.
  - Otherwise copy `data` in 1 or 2 contiguous slices around `pos = (size_t)(g_klog_write_seq & (KLOG_RING_SIZE - 1u))` and add `len` to `g_klog_write_seq`.
- **Existing Sink Preservation:**
  - `kernel/log/log.c`: `_log_writev()` calls `klog_ring_append(log_buf, (size_t)len)` once after `vsnprintf` (when `len > 0`), then proceeds to `LOG_TARGET_SERIAL` and `LOG_TARGET_FB` completely unchanged.
  - `kernel/core/printk.c`:
    - `serial_printk()` guards `if (i > 0)` and calls `klog_ring_append(buf_serial, (size_t)i)` after `vsprintf`, preserving serial output unchanged.
    - `color_printk()` guards `if (i > 0)` and calls `klog_ring_append(buf_color, (size_t)i)` while holding `Pos.lock` after `vsprintf` (before `color_write_fb_locked`), preserving framebuffer + fallback serial output unchanged.
  - **Double-logging avoidance:** `_log_writev()` calls `printk_fb_write()` (not `color_printk()`) and `write_serial_buf()` (not `serial_printk()`), so hooking `_log_writev()`, `color_printk()`, and `serial_printk()` does not double-record messages.

### 3.2 `/proc/dmesg` Reader (`kernel/fs/procfs.c`, `kernel/fs/procfs_snap.c`, `kernel/include/fs/procfs.h`)
- **Node Registration:**
  - Define `PROCFS_TYPE_DMESG` (`17`, next unused value in `kernel/include/fs/procfs.h`).
  - Add `"dmesg"` as `case 10:` in `procfs_readdir()` (`kernel/fs/procfs.c`) and update the trailing PID-listing call from `procfs_readdir_tasks(index, entry, 10)` to `procfs_readdir_tasks(index, entry, 11)` so it does not collide with the first PID entry.
  - Register `"dmesg"` in `procfs_iop_lookup()` with mode `S_IFREG | 0444`.
- **O(1) Cursor State (No 64 KiB Snapshot Allocation):**
  ```c
  struct klog_reader {
      uint64_t next_seq;
      uint64_t end_seq;
  };
  ```
  - `procfs_open_file` / `procfs_read_file` / `procfs_release_file` in `kernel/fs/procfs_snap.c` dispatch on `PROCFS_TYPE(f->node->fs_data) == PROCFS_TYPE_DMESG` to dedicated `klog_reader` handlers so `struct klog_reader` (16 bytes via `kmalloc(sizeof(struct klog_reader))`) stays cleanly separated from `struct procfs_snapshot`.
  - **`open_file`:** Takes `g_klog_lock` briefly to snapshot `uint64_t cur = g_klog_write_seq;`, sets `end_seq = cur` and `next_seq = (cur > KLOG_RING_SIZE) ? (cur - KLOG_RING_SIZE) : 0`. Bounding at `end_seq` guarantees finite EOF even under continuous kernel logging.
  - **`read_file(f, offset, size, buffer)`:**
    - `kernel/fs/file.c` advances `f->offset` on each `vfs_file_read()`. For `PROCFS_TYPE_DMESG`, the reader streams monotonically from `r->next_seq` up to `r->end_seq` (returning `0` when `size == 0` or `r->next_seq >= r->end_seq`).
    - Copies up to `min(size, KLOG_READ_CHUNK_MAX)` (`KLOG_READ_CHUNK_MAX = 4096`) into `buffer` under `g_klog_lock` in 1–2 wrap-around `memcpy`s, using zero large stack buffers.
    - **Overrun handling:** If concurrent writes advance `g_klog_write_seq - r->next_seq > KLOG_RING_SIZE`, compute `oldest = g_klog_write_seq - KLOG_RING_SIZE`, `dropped = oldest - r->next_seq`, set `r->next_seq = oldest`, and emit `"[klog: %llu bytes dropped]\n"` (formatted into a 64-byte stack buffer, copied up to `size`) before resuming live ring bytes.
  - **`release_file`:** `kfree(f->fs_private); f->fs_private = NULL;`.

### 3.3 Dual-Arch Kernel Build & Sanitizer Wiring
- Add `log/klog_ring.c` right next to `log/log.c` in `NEUTRAL_KERNEL_C_SOURCES` in `kernel/Makefile` (automatically compiled for both `x86_64-clang` and `aarch64-clang`).
- Unconditionally add `log/klog_ring.c` to `SAN_EARLY_STACK_LIST` in `kernel/sanitizer-exclude.mk` (matching `core/printk.c` and `log/log.c`, since `klog_ring_append()` is called directly from both during early boot).

---

## 4. Client Design: `user/bugreport`

### 4.1 Directory & Build Layout
- Location: `user/bugreport/`
  - `app.mk` — standard OS01 multi-file app manifest (`APP_SOURCES := main.c config.c collect.c tar.c http.c`, `APP_CFLAGS := -I.`). Links only standard libc (`$(USER_RUNTIME_ARCHIVE)`), zero GUI/mbedTLS dependencies, so it builds identically on `x86_64-clang` and `aarch64-clang`.
  - `bugreport.h` — internal module interfaces and compile-time limits.
  - `main.c` — CLI parsing, `signal(SIGPIPE, SIG_IGN)` setup, orchestration, exit codes.
  - `config.c` — `/etc/bugreport.conf` parser + URL parser (`http://<ipv4>[:<port>][/<path>]`).
  - `collect.c` — fault-isolated collectors + `manifest.json` writer.
  - `tar.c` — streaming POSIX `ustar` tar writer + `/bin/gzip -c` pipe wrapper.
  - `http.c` — HTTP/1.1 `POST` client using `O_NONBLOCK` + `poll()`.

### 4.2 Configuration & CLI Contract
- Default config file: `/etc/bugreport.conf` (shipped by `bugreport` package with safe placeholder/comments):
  ```ini
  # OS01 bugreport client configuration (LAN Phase 1)
  # server=http://192.168.1.10:8088
  # token=
  # timeout=15
  ```
- CLI options (override `/etc/bugreport.conf`):
  - `--server <url>` — target LAN server base URL (e.g., `http://10.0.2.2:8088`); posts to `<base>/api/v1/reports`.
  - `--token <str>` — optional shared LAN token sent in `X-Bugreport-Token`.
  - `--note <text>` — optional free-form human description recorded in `manifest.json`.
  - `--out <path>` — write archive to explicit local path and keep it even after upload.
  - `--no-upload` — collect and compress locally only (implies keeping the output archive).
  - `--timeout <sec>` — per-phase network timeout in seconds (default `15`, range `1..300`).
  - `--help` — usage summary.
- Exit codes:
  - `0`: collection succeeded and (if enabled) upload returned HTTP `2xx`.
  - `1`: usage/configuration error (e.g., missing `--server` when upload is enabled).
  - `2`: fatal local I/O error (cannot create archive).
  - `3`: collection succeeded and local archive preserved, but network upload failed.

### 4.3 Diagnostic Collection Scope & Archive Layout
Archive root directory: `bugreport-<boot8>-<ts>/` (where `<boot8>` is first 8 hex chars of `/proc/boot_id` or `"nobootid"`, and `<ts>` is UTC epoch seconds from `clock_gettime(CLOCK_REALTIME)` or monotonic fallback).

| Archive Path | Source | Notes / Limits |
| :--- | :--- | :--- |
| `manifest.json` | Generated by `bugreport` | Schema v1: `schema_version`, `timestamp_utc`, `boot_id`, `platform`, `uname` (`sysname`, `nodename`, `release`, `version`, `machine`), `note`, `compression`, `items[]` (`path`, `status`, `bytes`, `duration_ms`, `error`) |
| `kernel/dmesg.txt` | `/proc/dmesg` | Cap at `128 KiB` read safeguard |
| `proc/meminfo.txt` | `/proc/meminfo` | Direct file copy |
| `proc/stat.txt` | `/proc/stat` | Direct file copy |
| `proc/thermal.txt` | `/proc/thermal` | Direct file copy |
| `proc/netstat.txt` | `/proc/netstat` | Direct file copy |
| `proc/devices.txt` | `/proc/devices` | Direct file copy |
| `proc/platform.txt` | `/proc/platform` | Direct file copy |
| `proc/boot_id.txt` | `/proc/boot_id` | Direct file copy |
| `proc/block.txt` | `/proc/block` | Direct file copy |
| `proc/mounts.txt` | `/proc/mounts` | Direct file copy |
| `proc/statfs.txt` | `statfs("/")` | Formatted block size, total/free/avail blocks & inodes |
| `proc/pids/<pid>/status.txt` | `/proc/<pid>/status` | Enumerate numeric `/proc` entries; `ENOENT` treated as `skipped` |
| `proc/pids/<pid>/maps.txt` | `/proc/<pid>/maps` | Cap per-file at `64 KiB` |
| `proc/pids/<pid>/fd.txt` | `/proc/<pid>/fd/` | Enumerate numeric child entries (`PROCFS_TYPE_FD_ENTRY`), read each entry's target line (e.g. `"/dev/ptmx\n"`, `"pipe:[?]\n"`, `"socket:[?]\n"`), and emit `<fd> -> <target>\n` |
| `cmd/lspci.txt` | `/bin/lspci` | Subprocess capture (stdout+stderr), 5 s timeout, 64 KiB cap |
| `cmd/lsusb.txt` | `/bin/lsusb` | Subprocess capture, 5 s timeout, 64 KiB cap |
| `cmd/lsblk.txt` | `/bin/lsblk` | Subprocess capture, 5 s timeout, 64 KiB cap |
| `cmd/ipaddr.txt` | `/bin/ipaddr` | Subprocess capture, 5 s timeout, 64 KiB cap |
| `cmd/ospkg_list.txt` | `/bin/ospkg list` | Subprocess capture, 5 s timeout, 64 KiB cap |
| `etc/inittab.txt` | `/etc/inittab` | Whitelist only; never collect `/etc/dropbear/*` |
| `etc/profile.txt` | `/etc/profile` | Whitelist only |

- **Subprocess timeout implementation:** `pipe()` + `fork()` + `execv()` with `O_NONBLOCK` read end polled via `poll()` against a monotonic deadline (`CLOCK_MONOTONIC` + 5000 ms); on timeout, `kill(pid, SIGKILL)` + `waitpid()` and mark item `status: "timeout"` in `manifest.json`.
- **Staging & Streaming:**
  - `/tmp` is mounted as `tmpfs` by `kernel/fs/boot.c`. Because `ustar` headers require exact file sizes upfront, `collect.c` stages collected files under `/tmp/bugreport-<pid>-<ts>/`, writes `manifest.json` last, then `tar.c` streams the staged tree into `/bin/gzip -c` to produce the compressed `.tar.gz`, and recursively removes the staging directory before uploading.
  - All copy loops use a single 4 KiB buffer (static/heap, never > 4 KiB on stack).

### 4.4 Compression Strategy (`.tar.gz`)
- `tar.c` implements a clean POSIX `ustar` archive writer (512-byte header blocks, octal `size`/`mode`/`mtime`, standard unsigned-byte checksum, zero-padding to 512-byte boundary, two 512-byte zero EOF blocks).
- `main.c` installs `signal(SIGPIPE, SIG_IGN)` at startup so an early `/bin/gzip` exit (or peer TCP reset during upload) surfaces as `EPIPE` rather than terminating `bugreport`.
- Compression pipeline:
  1. Open destination archive fd (`O_WRONLY | O_CREAT | O_TRUNC`, mode `0600`).
  2. Create a pipe and `fork()` + `execv("/bin/gzip", ["gzip", "-c", NULL])` with `stdin = pipe_rd`, `stdout = archive_fd`.
  3. Parent streams all `ustar` blocks into `pipe_wr`, checking for short writes / `EPIPE`, closes `pipe_wr`, and `waitpid()`s for `gzip` exit status `0`.
  4. If `/bin/gzip` is missing (`ENOENT`), cleanly fall back to writing the uncompressed `.tar` directly to `archive_fd` (and update the filename suffix / `Content-Type` to `application/x-tar` + record `"compression": "none"` in `manifest.json`).

### 4.5 HTTP/1.1 LAN Uploader (`http.c`)
- **URL Parsing:** Supports `http://<ipv4>[:<port>]` (default port `80`). Rejects non-`http://` schemes clearly with an actionable error message (Phase 1 is LAN HTTP only). Uses `inet_pton(AF_INET, ...)` directly (and `getaddrinfo` if available for hostname resolution on LAN).
- **Non-blocking I/O & Timeouts:** OS01 `libc/include/sys/socket.h` does not expose `SO_RCVTIMEO`/`SO_SNDTIMEO`; therefore `http.c` sets `O_NONBLOCK` via `fcntl(fd, F_SETFL, ...)` and drives `connect()`, `send()`, and `recv()` through `poll()` with a wall-clock deadline from `clock_gettime(CLOCK_MONOTONIC)`.
- **Request Wire Format:**
  ```http
  POST /api/v1/reports HTTP/1.1
  Host: <host>:<port>
  User-Agent: OS01-bugreport/0.1
  Content-Type: application/gzip
  Content-Length: <exact_file_size>
  X-Bugreport-Filename: <basename>
  X-Bugreport-Token: <token>          (omitted if unset)
  Connection: close

  <raw archive bytes streamed in 4 KiB chunks>
  ```
- **Response Handling:** Parses HTTP status line (`HTTP/1.x <code> ...`). Treats `200`/`201` as success; prints server response body (truncated to 512 B) on both success and error. On any failure, preserves the local archive file and prints its path.

---

## 5. `ospkg v2` Integration

1. **Native Package Recipe:** `config/packages/bugreport/recipe.json`
   ```json
   {
     "format": 1,
     "name": "bugreport",
     "version": "0.1.0",
     "revision": 1,
     "domain": "runtime",
     "type": "user",
     "description": "OS01 diagnostic snapshot collector and LAN uploader",
     "license": "MIT",
     "license_files": [],
     "protected": false,
     "test_only": false,
     "depends": [
       "libc",
       "busybox"
     ],
     "conflicts": [],
     "config_files": [
       "/etc/bugreport.conf"
     ],
     "instance_dirs": [],
     "services": [],
     "applets": [],
     "links": [],
     "startup": [],
     "files": [
       {
         "from": "artifact/bugreport.elf",
         "mode": "0755",
         "path": "/bin/bugreport"
       },
       {
         "from": "source/config/bugreport.conf",
         "mode": "0644",
         "path": "/etc/bugreport.conf"
       }
     ]
   }
   ```
2. **Default Config File:** `config/bugreport.conf` (version-controlled template).
3. **Make Dependency Wiring:**
   - Add `$(OS01_ROOT)/config/bugreport.conf` to `PKG_NATIVE_SOURCE_FILES` in `mk/components/packages.mk` so edits to `config/bugreport.conf` invalidate the `ospkg v2` local repo stamp and recompose images.
   - Because `user/bugreport/app.mk` is auto-discovered by `user/apps.mk` into `USER_PROGRAMS`, `artifact/bugreport.elf` is built automatically for both `x86_64-clang` and `aarch64-clang`.
4. **Image-Set Placement & Budget Discipline:**
   - Do **not** add `bugreport` to `config/image-sets/base.json` so `base` stays within its strict `config/image-budget.json` cap (`max_files: 23`, `max_inodes_used: 158`).
   - Add `"bugreport"` to `config/image-sets/compat.json` (and optionally `dev.json` / `ssh.json`), and allow installing it onto any `base` image at runtime via `ospkg install bugreport` or at build time via `EXTRA_PKGS=bugreport`.

---

## 6. Minimal LAN Receiver (`tools/bugreport_server/server.py`)

- **Runtime:** Python 3.9+ standard library only (`argparse`, `hmac`, `http.server.ThreadingHTTPServer`, `json`, `os`, `pathlib`, `re`, `threading`, `time`). Zero external pip packages, zero Web UI, zero database/index.
- **Concurrency & Timeout:** Uses `http.server.ThreadingHTTPServer` (with `daemon_threads = True`) and sets a per-connection socket timeout (`self.connection.settimeout(timeout_sec)`, default `30s`) inside `setup()` so a stalled client cannot block `/healthz` or concurrent uploads.
- **CLI:**
  ```bash
  python3 tools/bugreport_server/server.py \
      --host 0.0.0.0 \
      --port 8088 \
      --out-dir ./bugreports \
      [--token <shared-secret>] \
      [--max-mb 16] \
      [--timeout 30]
  ```
- **Endpoints:**
  - `GET /healthz` → `200 OK`, `{"ok": true}`
  - `POST /api/v1/reports`:
    1. If `--token` is configured, compare `X-Bugreport-Token` via `hmac.compare_digest`; mismatch → `401 Unauthorized`.
    2. Require integer `Content-Length` (`0 < len <= max_bytes`): missing → `411 Length Required`; non-integer or `<= 0` → `400 Bad Request`; `> max_bytes` → `413 Payload Too Large`.
    3. Sanitize `X-Bugreport-Filename` (basename only, strip anything outside `[A-Za-z0-9._-]`, cap length at 96 chars, fallback `bugreport.tar.gz`). Prefix with UTC timestamp + sanitized client IP: `<YYYYMMDD-HHMMSS>_<client_ip>_<safe_name>` (with collision counter if needed).
    4. Stream body in 64 KiB chunks into `<out_dir>/.<final_name>.part.<pid>.<tid>`, verifying exact byte count (returning `400`/`408` on EOF truncation or socket timeout) and checking magic bytes (`1f 8b` when `Content-Type` is `application/gzip`, or non-empty for `application/x-tar`).
    5. `fsync` + `os.replace()` into `<out_dir>/<final_name>`. On any I/O, timeout, or truncation error, unlink the `.part` file and return `400`/`408`/`500`.
    6. Return `201 Created` with `{"ok": true, "saved_as": "<final_name>", "bytes": <n>}` and log one concise line to stdout.
  - Any other method/path → `404 Not Found` / `405 Method Not Allowed`.

---

## 7. Security & Privacy Boundaries (Phase 1)

- **LAN-only trust model:** Plain HTTP is acceptable strictly within the user's trusted LAN; server prints a startup notice reminding that it binds unencrypted HTTP.
- **No secret exfiltration:** Client collects only explicit whitelisted `/etc` files (`inittab`, `profile`) and never reads `/etc/dropbear/*`, `/etc/shadow`, or user home directories.
- **Server hardening:** Strict `Content-Length` cap, constant-time token comparison, filename sanitization preventing path traversal, per-connection socket timeouts, and atomic `.part` → rename writes.

---

## 8. Verification & Acceptance Criteria

1. **Host unit tests (`hosttests/`):**
   - `test_klog_ring`: empty read, partial/chunked reads, ring wrap-around, `dropped` counter & drop marker injection, oversized single write (`len > KLOG_RING_SIZE`), open-time `end_seq` snapshot termination.
   - `test_bugreport_logic`: `ustar` header checksum/alignment verification, `manifest.json` escaping, config & URL parser edge cases.
   - Register new hosttests in `config/test-catalog.json` and pass `make check-test-catalog test-host`.
2. **Server unit tests (`tools/bugreport_server/test_server.py`):**
   - `GET /healthz`, valid gzip upload + atomic file verification, `401` invalid token, `411` missing `Content-Length`, `400` zero/truncated body, `413` oversized payload, path traversal filename sanitization (`../../etc/passwd`), concurrent upload + `/healthz`.
3. **`ospkg v2` recipe & composition checks:**
   - `tools/pkg/native.py` validates `config/packages/bugreport/recipe.json` for both `x86_64` and `aarch64`.
   - `base` image budget remains green; `compat` (and `EXTRA_PKGS=bugreport`) composes `/bin/bugreport` and `/etc/bugreport.conf` cleanly.
4. **Dual-arch build & ELF audits:**
   - `PROFILE=x86_64-clang` and `PROFILE=aarch64-clang` kernel + user builds pass, plus `scripts/audit_libc_api.py --audit` and `tools/tests/audit_user_pie.py`.
5. **QEMU end-to-end verification:**
   - Start `tools/bugreport_server/server.py` on host, boot OS01 in QEMU (`-netdev user`), run `/bin/bugreport --server http://10.0.2.2:<port> --note "qemu-e2e"`, verify HTTP `201`, and verify host-side `tar -tzf` contains `manifest.json`, `kernel/dmesg.txt`, `/proc/*`, and `cmd/*`.
