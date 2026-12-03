#!/usr/bin/env python3
"""OS01 test runner — launches QEMU with serial pipe, feeds commands, checks output.

Task 5 of the lightweight test-framework plan (spec §5.3): the
QEMU process boundary now delegates to ``ProcessSession`` so a
single deadline, monotonic-timeout, and process-group kill covers
every suite.  The existing ``TestRunner`` interface is preserved —
``start_qemu`` / ``send_line`` / ``read_until`` / ``cleanup`` are
the only public surface the suite functions consume.

Two transports remain available:

  * ``serial_stdio=True``  → ``-serial stdio`` and a writable
    stdin.  Used by ``test_gfx`` so the runner can type shell
    commands into BusyBox.  Serial output is captured by the
    ProcessSession's stdout pipe (``process.text``) and surfaced
    via ``read_until``.

  * ``serial_stdio=False`` (default) → ``-serial file:<path>`` and
    a closed stdin.  Used by ``test_boot``, ``test_systest``,
    ``test_inittab_phase``, ``test_network``, ``test_resolution``
    (and the driver-matrix delegate).  The runner polls the
    serial log file directly; ProcessSession still owns the QEMU
    process lifecycle, log files, and timeout.

``SMP`` (effective QEMU CPU count) is recorded on the TestRunner
and used in the ``-smp`` argv token.  When both ``SMP`` and the
legacy ``QEMU_SMP`` are set they must agree — a mismatch raises
``SystemExit`` before ``start_qemu`` is allowed to spawn QEMU.

``ProcessSession`` is overridable via the ``session_factory``
constructor kwarg.  Every fixture in
``qemutests/test_run_test_harness.py`` and
``qemutests/test_gfx_runner.py`` installs a ``FakeProcessSession``
factory to bypass the real subprocess.Popen boundary.
"""

import sys
import os
import hashlib
import subprocess
import re
import time
import argparse
import tempfile
import http.server
import socketserver
import socket
import threading
import traceback
from pathlib import Path

# mk/components/run.mk invokes this runner as a *script*
# (``python3 qemutests/run_test.py $(SUITE)``), which puts ``sys.path[0]``
# on the *qemutests* directory — not the repo root — so ``import
# qemutests.*`` below would fail and be swallowed by the ``except
# ImportError`` guards (leaving ``ProcessSession = None`` until a QEMU
# launch raises "ProcessSession is unavailable").  Bootstrap the repo root
# explicitly so the runner works both as a script and as
# ``python3 -m qemutests.run_test``.  Keeping ``qemutests/`` on the path
# also preserves the bare ``from test_resolution_switcher import ...`` at
# main().  Idempotent: the root is added at most once.
_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
DISK_IMG = os.environ.get("DISK_IMG", "disk.img")
TIMEOUT = int(os.environ.get("TEST_TIMEOUT", "60"))

# The x86 UEFI firmware is profile-private (build/<profile>/firmware/OVMF.fd)
# and must be passed explicitly by the caller. There is deliberately NO
# fallback to the source-tree boot/uefi/OVMF.fd. The check runs at module
# load — before any QEMU process can start.
OVMF_FIRMWARE = os.environ.get("OVMF_FIRMWARE")
if not OVMF_FIRMWARE or not os.path.isfile(OVMF_FIRMWARE):
    raise SystemExit("OVMF_FIRMWARE must name a readable firmware file")

# Number of guest CPUs passed to QEMU -smp (default: single CPU, the
# historical behavior). Validated at module load — before any QEMU
# process can start.
QEMU_SMP = os.environ.get("QEMU_SMP", "1")
if not QEMU_SMP.isdigit() or int(QEMU_SMP) < 1:
    raise SystemExit(
        f"QEMU_SMP must be a positive integer, got {QEMU_SMP!r}")

# ProcessSession — spec §5.3 of the test-framework plan.  Tasks 3
# established the frozen interface; the import here is the only
# connection between the legacy runner and the new harness layer.
# Import guarded so the legacy _FakePopen fixtures (test_gfx_runner.py)
# can monkey-patch ``run_test.subprocess.Popen`` without needing the
# harness module available.
try:
    from qemutests.harness.process import ProcessSession
except ImportError:  # pragma: no cover
    ProcessSession = None  # type: ignore[assignment]

# RunArchive + RunReport (spec §7.2).  The harness owns the evidence
# directory under ``build/<profile>/logs/tests/<suite>/<UTC>-<uuid>/``
# and writes ``result.json`` after every QEMU run.  Imported with the
# same guard as ProcessSession so legacy test_gfx_runner fixtures can
# monkey-patch ``run_test.subprocess.Popen`` without needing the
# harness submodule installed.
try:
    from qemutests.harness.result import RunArchive, RunReport, parse_v1
except ImportError:  # pragma: no cover
    RunArchive = None  # type: ignore[assignment]
    RunReport = None  # type: ignore[assignment]
    parse_v1 = None  # type: ignore[assignment]

from qemutests.harness.observe import panic_in as _panic_in, panic_window
from qemutests.harness.qemu_cmd import build_qemu_x86


def _sha256_path(path):
    """Return the hex SHA-256 of ``path``, or None if it is unreadable."""
    try:
        h = hashlib.sha256()
        with open(path, "rb") as fp:
            for chunk in iter(lambda: fp.read(1 << 20), b""):
                h.update(chunk)
        return h.hexdigest()
    except (OSError, TypeError):
        return None


class TestRunner:
    def __init__(self, disk_img, timeout=TIMEOUT,
                 extra_qemu_args=None, snapshot=False,
                 smp=None, qemu_smp=None,
                 session_factory=None, suite="phase-0"):
        self.disk_img = disk_img
        self.timeout = timeout
        self.extra_qemu_args = list(extra_qemu_args) if extra_qemu_args else []
        self.snapshot = snapshot
        self.suite = suite
        # SMP / QEMU_SMP conflict check (spec §7.1).  All three sources
        # (kwarg smp, kwarg qemu_smp, QEMU_SMP env var) must agree
        # before any QEMU spawn.  ``smp`` is the preferred name going
        # forward.
        env_qemu_smp = os.environ.get("QEMU_SMP")
        if (smp is not None and qemu_smp is not None
                and str(smp) != str(qemu_smp)):
            raise SystemExit(
                f"ERROR: SMP={smp} conflicts with legacy QEMU_SMP={qemu_smp}"
            )
        if (smp is not None and env_qemu_smp
                and str(smp) != env_qemu_smp):
            raise SystemExit(
                f"ERROR: SMP={smp} conflicts with env QEMU_SMP={env_qemu_smp}"
            )
        if (qemu_smp is not None and env_qemu_smp
                and str(qemu_smp) != env_qemu_smp):
            raise SystemExit(
                f"ERROR: QEMU_SMP={qemu_smp} conflicts with "
                f"env QEMU_SMP={env_qemu_smp}"
            )
        self.smp = smp
        self.qemu_smp = qemu_smp
        self._effective_smp = (
            str(smp) if smp is not None
            else (str(qemu_smp) if qemu_smp is not None else QEMU_SMP)
        )
        # Session factory: tests install a stand-in (see FakeProcessSession
        # in qemutests/test_run_test_harness.py).  Default: the real
        # ProcessSession.
        if session_factory is None and ProcessSession is not None:
            self._session_factory = ProcessSession
        else:
            self._session_factory = session_factory
        # State.
        self.process = None        # ProcessSession (or FakeProcessSession)
        self.proc = None           # legacy alias for `process`
        self.serial_path = None
        self._serial_stdout_fp = None
        self._run_dir = None
        self._is_serial_stdio = False
        # RunArchive (spec §7.2): populated by start_qemu() when the
        # OS01_BUILD_DIR env var is set.  ``run_archive = None`` when
        # the runner is invoked outside a build context (the legacy
        # path used by host-only unit tests).
        self.run_archive = None
        # RunReport evidence (spec §7.2): the input image is hashed
        # before launch and again after the run so a mid-run mutation
        # (QEMU writing the disk) is detectable; the wall-clock duration
        # is measured from launch.
        self._started_monotonic = None
        self._image_sha_before = None

    def start_qemu(self, network=False, serial_stdio=False,
                   extra_qemu_args=None, snapshot=False, run_dir=None,
                   net_hostfwd=None):
        """Launch QEMU.

        With ``serial_stdio=False`` (default) the historical
        file-serial contract is preserved: serial output is captured
        to a temp file via ``-serial file:<path>`` and stdin is
        ``DEVNULL`` (the suite never types into QEMU).

        With ``serial_stdio=True`` the runner uses ``-serial stdio``
        so its own stdin/stdout ARE the serial port: the runner can
        type shell commands at the BusyBox prompt.  Serial output is
        also captured by the ProcessSession's stdout pipe (``text``).

        ``extra_qemu_args`` is a list of argv tokens appended to the
        default QEMU invocation (e.g., second -netdev, alternate
        -machine, or extra -device).  ``snapshot=True`` appends
        ``-snapshot`` so writes to disk are discarded on shutdown.

        The QEMU process boundary is owned by a ProcessSession
        (spec §5.3) — argv-only, monotonic deadline, persistent
        log files, process-group cleanup.  The factory used to
        construct the session is ``self._session_factory``; tests
        install a FakeProcessSession to bypass real subprocess.Popen.
        """
        # Merge instance-level extra args with per-call overrides.
        all_extra = list(self.extra_qemu_args)
        if extra_qemu_args:
            all_extra += list(extra_qemu_args)
        use_snapshot = bool(snapshot or self.snapshot) and ("-snapshot" not in all_extra)

        # RunReport evidence (spec §7.2): snapshot the input image hash
        # and the wall-clock start time now, before QEMU can write the
        # disk, so _write_run_report records a real before/after pair and
        # a real duration.
        self._started_monotonic = time.monotonic()
        self._image_sha_before = _sha256_path(self.disk_img)

        # Allocate run_dir for the ProcessSession.
        # RunArchive integration (spec §7.2): when OS01_BUILD_DIR is
        # set, the runner creates an archive under
        # ``build/<profile>/logs/tests/<suite>/<UTC>-<uuid>/`` so the
        # suite's evidence is preserved at a stable, predictable
        # path.  When the env var is absent (host-only unit tests
        # that don't care about evidence), fall back to the legacy
        # mkdtemp in /tmp.  The factory can still override run_dir
        # explicitly via the ``run_dir`` kwarg.
        if run_dir is None:
            build_dir = os.environ.get("OS01_BUILD_DIR")
            if build_dir and RunArchive is not None:
                archive = RunArchive.create(
                    build_dir=Path(build_dir), suite=self.suite,
                )
                self.run_archive = archive
                run_dir = archive.run_dir
            else:
                run_dir = Path(tempfile.mkdtemp(prefix="os01-qemu-"))
        self._run_dir = run_dir

        # For file-serial mode, allocate the serial log path.
        if not serial_stdio:
            serial_log = tempfile.NamedTemporaryFile(
                prefix="os01_serial_", suffix=".log", delete=False)
            self.serial_path = serial_log.name
            serial_log.close()
        else:
            # ProcessSession owns stdout.log; expose it as serial_path
            # for legacy callers / fixture staging.
            self.serial_path = str(run_dir / "stdout.log")
        self._is_serial_stdio = bool(serial_stdio)

        # -machine pc drops the on-board SATA function so the
        # ``no-ahci`` case can boot virtio-blk-pci as the root disk.
        machine = "q35"
        if any(a == "pc" for a in all_extra):
            machine = "pc"
            cleaned = []
            skip = 0
            for i, a in enumerate(all_extra):
                if skip:
                    skip -= 1
                    continue
                if a == "-machine" and i + 1 < len(all_extra) and \
                        all_extra[i + 1] == "pc":
                    skip = 1
                    continue
                cleaned.append(a)
            all_extra = cleaned
        net_extra = []
        if network:
            nic = os.environ.get("NETWORK_NIC", "e1000")
            nic_dev = "virtio-net-pci,netdev=net0,disable-modern=on" if nic == "virtio" else "e1000,netdev=net0"
            netdev_arg = "user,id=net0,dhcpstart=10.0.2.20"
            if net_hostfwd:
                netdev_arg += f",hostfwd={net_hostfwd}"
            net_extra = ["-netdev", netdev_arg,
                         "-device", nic_dev]
        args = build_qemu_x86(
            qemu=QEMU,
            firmware=OVMF_FIRMWARE,
            image=self.disk_img,
            smp=self._effective_smp,
            serial="stdio" if serial_stdio else "file",
            serial_path=None if serial_stdio else self.serial_path,
            snapshot=use_snapshot,
            machine=machine,
            extra=net_extra + all_extra,
        )

        # Construct ProcessSession via the injected factory (or directly).
        if self._session_factory is None:
            raise RuntimeError(
                "ProcessSession is unavailable; cannot launch QEMU"
            )
        self.process = self._session_factory(
            argv=args,
            run_dir=run_dir,
            timeout_s=self.timeout,
            writable_stdin=bool(serial_stdio),
        )
        self.process.start()
        # Legacy alias: tests that imported `_FakePopen.last_instance`
        # can read ``tester.proc.args`` against the session's argv.
        self.proc = self.process

    def _read_available(self):
        """Read the serial log file (file-serial mode).  ProcessSession's
        ``text`` is the serial-stdio source.

        For FakeProcessSession-backed tests (no real QEMU writes to
        the serial file), the file is empty; the runner falls back
        to ``process.text`` so the file-serial polling path still
        sees the staged chunks.
        """
        if self._is_serial_stdio:
            return self.process.text.encode("utf-8", errors="replace") if self.process else b""
        if not self.serial_path:
            return b""
        try:
            with open(self.serial_path, 'rb') as f:
                data = f.read()
        except (OSError, IOError):
            data = b""
        # Empty file + fake session with staged text → use the fake's
        # text as the source.
        if not data and self.process is not None:
            text = getattr(self.process, "text", "") or ""
            if text:
                return text.encode("utf-8", errors="replace")
        return data

    def read_until(self, pattern, timeout=None):
        """Read serial output until pattern matches. Returns the match or None.

        In ``serial_stdio=True`` mode the source is the ProcessSession's
        stdout pipe (``text``).  In ``serial_stdio=False`` mode the
        source is the file QEMU writes to (``serial_path``) — the
        existing file-polling loop is preserved for backwards
        compatibility with file-serial suites.
        """
        if self.process is None:
            return None
        if self._is_serial_stdio:
            if isinstance(pattern, str):
                result = self.process.wait_for(lambda s: pattern in s)
                if not result:
                    return None
                return result
            # Compiled regex: return a ``re.Match`` object so the
            # legacy ``m.group(0)`` callers keep working.  We match
            # against the accumulated text; on no match we return
            # None (predicate-fail semantics).
            text = self.process.text
            m = pattern.search(text)
            if m:
                return m
            # Wait for the predicate to match.
            matched_slice = self.process.wait_for(
                lambda s: bool(pattern.search(s))
            )
            if not matched_slice:
                return None
            return pattern.search(self.process.text)
        # File-serial mode: legacy file-polling loop.
        if timeout is None:
            timeout = self.timeout
        elif self.timeout is not None:
            timeout = min(timeout, self.timeout)
        deadline = time.time() + (timeout if timeout is not None else 0)
        buf = ""
        last_size = 0

        while time.time() < deadline:
            data = self._read_available()
            if len(data) > last_size:
                # New data available
                text = data[last_size:].decode('utf-8', errors='replace')
                sys.stdout.write(text)
                sys.stdout.flush()
                buf += text
                last_size = len(data)

                if isinstance(pattern, str):
                    if pattern in buf:
                        return buf
                else:
                    m = pattern.search(buf)
                    if m:
                        return m

            if self.process._proc and self.process._proc.poll() is not None:
                # QEMU exited — read any remaining output
                data = self._read_available()
                if len(data) > last_size:
                    text = data[last_size:].decode('utf-8', errors='replace')
                    sys.stdout.write(text)
                    sys.stdout.flush()
                    buf += text
                break

            time.sleep(0.5)

        # Timeout: dump what we have
        print(f"\n[TEST] TIMEOUT waiting for pattern: {pattern}")
        print(f"[TEST] Last output: {buf[-500:]}")
        # If this was a systest run, surface the last test that completed so a
        # hang is attributable to a specific test name.
        last = [l for l in buf.splitlines()
                if '[PASS]' in l or '[FAIL]' in l or 'SYS TEST] RESULT' in l]
        if last:
            print(f"[TEST] Last completed test: {last[-1]}")
        return None

    def send(self, text):
        """Send a raw string to the QEMU stdin pipe (serial-stdio mode).

        Raises if QEMU was started in file-serial mode (no writable
        stdin).  The bytes are flushed before returning so a
        subsequent wait_for_prompt() can rely on QEMU having
        received them.
        """
        if self.process is None:
            raise RuntimeError("QEMU not started")
        if not self._is_serial_stdio:
            raise RuntimeError(
                "send() requires serial_stdio=True (stdin pipe is closed in file-serial mode)")
        self.process.send(text.encode("utf-8"))

    def send_line(self, text):
        """Send a command line (text + ``\\n``) and flush.

        Used by the gfx suite to invoke ``/bin/test_gfx`` after the
        shell prompt is observed.  Other suites never call this.
        """
        self.send(text + "\n")

    def wait_for_prompt(self, timeout=None):
        """Wait for the shell prompt."""
        return self.read_until("# ", timeout=timeout)

    def cleanup(self):
        if self.process is not None:
            try:
                self.process.close()
            except Exception:
                pass
            self.process = None
            self.proc = None
        if self._serial_stdout_fp is not None:
            try:
                self._serial_stdout_fp.close()
            except OSError:
                pass
            self._serial_stdout_fp = None
        # Only unlink the serial file in file-serial mode.  In
        # serial-stdio mode self.serial_path aliases run_dir/stdout.log
        # for legacy callers (see start_qemu's "ProcessSession owns
        # stdout.log" comment) — unlinking it would delete the QEMU
        # serial trace the artifact uploader needs.
        if self.serial_path and os.path.exists(self.serial_path) and not self._is_serial_stdio:
            try:
                os.unlink(self.serial_path)
            except OSError:
                pass
            self.serial_path = None


def _observe_panic(tester) -> bool:
    """Run the 1-second post-marker panic window; return True if a panic fired."""
    if tester.process is None:
        return False
    try:
        panicked = panic_window(tester.process, 1.0)
    except Exception:
        panicked = False
    if panicked:
        print("FAIL: kernel panic in 1-second observation window")
        return True
    return False


def test_boot(tester):
    """Phase 0 test: verify kernel boots, boot-log markers appear in
    order, and the shell runs."""
    tester.start_qemu()

    # Wait for evidence of boot — init banner. read_until() returns the
    # whole buffer, so the ordered boot-marker assertion below runs on
    # everything printed up to (and including) the banner.
    booted = tester.read_until("init: running as PID 1", timeout=25)
    if not booted:
        print("FAIL: Kernel did not boot")
        return False

    # Boot-log markers, in serial-output order.
    #
    # Post-Task 6: BSP per-CPU registration runs BEFORE the
    # filesystem/TTY phase at every SMP count, so the "percpu: N
    # CPU(s) registered" marker always precedes TTY creation, which
    # precedes the /dev/null probe, which precedes the init banner.
    # Both single- and multi-CPU branches enforce this ordering —
    # BSP percpu runs even at SMP=1 (num_cpus=1 after the BSP loop).
    effective_smp = int(tester._effective_smp)
    if effective_smp > 1:
        markers = (
            rf"percpu: {effective_smp} CPU\(s\) registered"
            r".*tty: console TTY created"
            r".*devfs: /dev/null read=0 write=4"
            r".*OS01 Init v1\.0"
            r".*init: running as PID 1"
        )
    else:
        markers = (
            rf"percpu: {effective_smp} CPU\(s\) registered"
            r".*tty: console TTY created"
            r".*devfs: /dev/null read=0 write=4"
            r".*OS01 Init v1\.0"
            r".*init: running as PID 1"
        )
    if not re.search(markers, booted, re.DOTALL):
        print("FAIL: boot-log markers missing or out of order "
              f"(QEMU_SMP={tester._effective_smp})")
        return False

    # Wait for shell prompt
    prompt = tester.read_until("# ", timeout=15)
    if not prompt:
        print("FAIL: No shell prompt")
        return False

    # 1-second observation window (spec §5.3): a kernel panic that
    # arrives within observe(1) after the prompt is treated as a
    # late fault — the run FAILs even though boot succeeded.  This
    # closes the "kernel crashes 100 ms after the prompt" hole.
    if _observe_panic(tester):
        return False

    print("PASS: Kernel booted, boot markers verified, shell prompt appeared")
    return True


def test_dynamic_smp_product(tester):
    """x86 product-image dynamic-SMP last-CPU user-task acceptance.

    P4 Task 12b spec §4.1 item 5.  Unlike ``SUITE=dynamic-smp`` (the
    KERNEL_SELFTEST image, which compiles without userspace), this suite
    boots the NORMAL product image and drives the bounded-batch
    ``/bin/dynamic_smp_probe`` user program through the BusyBox shell.
    The suite passes only when the guest emits the last-CPU user-task
    success row (its own /proc/self/status CPU field == N-1, a real user
    memory access and an mmap/mprotect/munmap operation) plus the
    bounded-batch summary; startup- or prompt-only output fails.
    """
    cpus = max(1, int(getattr(tester, "_effective_smp", "1") or 1))
    # High-core product boots plus the bounded fork/exec batch need more
    # than the framework's 60 s default.  Set before start_qemu(): the
    # session's overall deadline is captured at spawn time.
    tester.timeout = max(tester.timeout, 90 + 2 * cpus)
    tester.start_qemu(serial_stdio=True)

    if not tester.read_until("init: running as PID 1", timeout=tester.timeout):
        print("FAIL: product kernel did not reach init")
        return False
    if not tester.read_until("# ", timeout=tester.timeout):
        print("FAIL: product shell prompt did not appear")
        return False

    tester.send_line("/bin/dynamic_smp_probe")
    summary = tester.read_until(
        re.compile(r"\[dynamic-smp\] user-task-summary[^\n]*result=PASS"),
        timeout=tester.timeout,
    )
    if summary is None:
        print("FAIL: /bin/dynamic_smp_probe did not report a passing "
              "last-CPU user-task summary")
        return False

    if _observe_panic(tester):
        return False

    text = tester._read_available().decode("utf-8", errors="replace")
    from qemutests.dynamic_smp_test import parse_user_task_evidence
    ok, errors = parse_user_task_evidence(text, cpus)
    if not ok:
        for error in errors:
            print(f"FAIL: dynamic-smp-product evidence: {error}")
        return False

    print(f"PASS: dynamic-smp-product cpus={cpus} last-CPU user task")
    return True


def test_systest(tester):
    """Run systest; validate protocol v1 as the only success gate.

    The guest publishes a protocol-v1 trace (``[TEST] START/SELECT/
    BEGIN/terminal/END``) from the ``tests[]`` table in
    ``user/systest.c``.  ``parse_v1`` is the *only* success gate: it
    enforces exact SELECT/BEGIN/terminal set equality, count arithmetic,
    at least one PASS, and — when ``SYSTEST_CASE`` selects a single case
    — that the declared *and* observed IDs equal that case.  The legacy
    ``[SYS TEST] RESULT`` line is retained purely as the COW handshake's
    completion signal; it no longer decides pass/fail.

    ``SYSTEST_CASE`` (written by ``mk/components/run.mk`` alongside the
    private ``inittab.systest.case``) names the requested case; an
    unset/empty value runs the full table.

    The deadline scales with the effective SMP count.  The base 60s
    budget covers the scheduled 1/2/4 CPU matrix in CI (each run
    finishes in ~60s of QEMU time).  At SMP=5/6/7/8 the boot + per-CPU
    synchronization overhead during the COW TTY handshake and the
    syscall table pushes the wall-clock past 60s; without scaling the
    runner trips the deadline and reports ``systest did not complete``
    even though the guest is still emitting valid trace records — see
    CI run 38235268805 (scheduled full-matrix job, 8-CPU systest
    flake).  +10s per VCPU above 4 keeps the higher counts safely
    inside the budget.
    """
    requested_case = os.environ.get("SYSTEST_CASE") or None
    # SMP-aware deadline: ProcessSession's overall QEMU timeout is
    # derived from ``tester.timeout`` (passed in ``start_qemu``), so
    # bump it before the spawn so the child isn't killed mid-run at
    # SMP>=5.  ``tester`` is single-use per suite, so mutating
    # ``tester.timeout`` here has no cross-suite effect.
    effective_smp = max(1, int(getattr(tester, "_effective_smp", "1") or 1))
    systest_base_s = int(os.environ.get("SYSTEST_TIMEOUT") or 60)
    systest_timeout_s = systest_base_s + max(0, effective_smp - 4) * 10
    tester.timeout = systest_timeout_s
    tester.start_qemu(serial_stdio=True)
    deadline = time.monotonic() + systest_timeout_s
    # Each region's child signals only after fork, immediately before read.
    # Exact markers prevent replaying input for a previously handled region.
    result_pattern = r"(\[SYS TEST\] RESULT:|'/bin/terminal|BusyBox v)"
    m = None
    for region in range(4):
        pattern = re.compile(rf"\[COW TTY READY {region}\]|{result_pattern}")
        m = tester.read_until(pattern, timeout=max(0, deadline - time.monotonic()))
        if not m:
            print("FAIL: systest did not complete")
            return False
        if "COW TTY READY" not in m.group(0):
            break
        # The handshake payload is exactly 4 bytes: the guest's tty read
        # consumes ``"COW!"`` verbatim, and anything extra — send_line's
        # trailing newline in particular — stays in the tty input buffer
        # and shifts every later region's stream by one byte (region 0
        # passes, regions 1-3 read "\nCOW" and FAIL the memcmp).
        tester.send("COW!")
    if m and "COW TTY READY" in m.group(0):
        m = tester.read_until(re.compile(result_pattern),
                              timeout=max(0, deadline - time.monotonic()))
    if not m:
        print("FAIL: systest did not complete")
        return False
    matched = m.group(0)
    if "'/bin/terminal" in matched or "BusyBox v" in matched:
        print("FAIL: disk.img is not a systest build (booted /bin/terminal "
              "instead of /bin/systest). Rebuild with: make OS01_SYSTEST=1 test-qemu SUITE=systest")
        return False

    # RESULT line matched — the tail it belongs to may still be
    # trickling out of the emulated UART (the match fires as soon as
    # the ``RESULT:`` bytes arrive, with the ``[TEST] END`` record
    # still in the pipe), so the 1-second observation window below is
    # what drains the rest of the trace into the session.
    time.sleep(2)

    # 1-second observation window (spec §5.3): a kernel panic that
    # arrives within observe(1) after the RESULT line FAILs the run
    # even though the protocol records say PASS.
    if _observe_panic(tester):
        return False

    # Snapshot the trace only AFTER the observation window has drained
    # the session — ``_read_available()`` (serial-stdio mode) returns
    # the bytes received so far, and anything not yet drained (the
    # ``[TEST] END`` record above all) must be received before
    # parse_v1 validates the trace.
    output = tester._read_available().decode('utf-8', errors='replace')

    # Protocol v1 is the only success gate (spec §6.1 / §6.2).
    if parse_v1 is None:
        print("FAIL: harness parse_v1 unavailable; cannot validate systest")
        return False
    pr = parse_v1(output, suite="systest", requested_case=requested_case)
    if not pr.ok:
        for err in pr.errors:
            print(f"FAIL: systest protocol: {err}")
        return False
    if pr.failed > 0:
        # ``pr.reasons`` holds BOTH the FAIL and the SKIP reasons —
        # ``parse_v1`` writes either terminal kind into the same map.
        # ``pr.terminal_status`` is the only field that tells them
        # apart, so classify on it: an optional case that skipped (e.g.
        # ``sendto_user_boundaries`` — the systest QEMU boots without a
        # NIC, so ``socket()`` fails) is NOT a failure and must not be
        # printed under the "FAIL:" prefix.  Printing it as one sent
        # triage hunting for a second bug that does not exist (CI run
        # 46257776843).  A required case that skipped never reaches this
        # branch: ``parse_v1`` already reported it as a protocol error.
        for cid, reason in sorted(pr.reasons.items()):
            if pr.terminal_status.get(cid) == "SKIP":
                print(f"SKIP: systest case {cid}: {reason}")
            else:
                print(f"FAIL: systest case {cid}: {reason}")
        return False

    # ── Unified product stack capacity (plan 2026-12-03-x86-user-stack-4k) ──
    # ``parse_v1`` already enforces SELECT/BEGIN/terminal set equality, so a
    # case that never ran cannot reach here.  These gates additionally demand
    # an *independent* PASS terminal: the two dual-arch stack cases must be
    # selected on every architecture, and whichever of the three the table
    # selected must carry its own PASS record instead of riding on the
    # suite's count arithmetic.  Skipped entirely when SYSTEST_CASE narrowed
    # the run to a single case.
    if requested_case is None:
        normalized = output.replace("\r", "")
        for stack_case in ("user_stack_bounds_cow",
                           "user_stack_exec_payload"):
            if not re.search(rf"^\[TEST\] SELECT {stack_case}\b",
                             normalized, re.MULTILINE):
                print(f"FAIL: systest did not select {stack_case}")
                return False
        for stack_case in ("user_stack_bounds_cow",
                           "user_stack_exec_payload",
                           "user_stack_signal_cow"):
            if not re.search(rf"^\[TEST\] SELECT {stack_case}\b",
                             normalized, re.MULTILINE):
                continue          # x86-only row on a non-x86 table
            if not re.search(rf"^\[TEST\] PASS {stack_case}\b",
                             normalized, re.MULTILINE):
                print(f"FAIL: systest missing explicit [TEST] PASS {stack_case}")
                return False

    # ── T2 serial-window gates ─────────────────────────────────
    # The exit codes prove the exec layer and ld.so agreed on the
    # outcome; these windows additionally pin WHERE each failure came
    # from, so a vacuous pass (right rc, wrong path) still fails the
    # suite.  Boundaries are the protocol's own per-case records —
    # each case opens with "[TEST] BEGIN <id>" and closes with the
    # SAME id's PASS/FAIL/SKIP terminal ([TEST] END only appears at
    # suite end).  Only the T2 cases are checked, and only when they
    # actually ran (SYSTEST_CASE may filter them out); no global scan
    # — T1's exec_interp window legitimately contains the skeleton's
    # [LDSO-ENTER] too.
    if not _check_ldso_serial_windows(output, requested_case):
        return False

    if requested_case is not None:
        print(f"PASS: case {requested_case} passed")
    else:
        print(f"PASS: all {pr.passed} syscall tests passed")
    return True


# Per-case serial evidence rules.  Every rule names how many ld.so
# execs the case drives (groups delimited by [LDSO-ENTER] lines) and
# what EACH group must contain, in order — markers cannot be borrowed
# from a later exec, and a missing group is a failure, not a skip.
T2_SERIAL_CASES = (
    # (case id, exec count, ordered markers per group, required per group,
    #  forbidden anywhere in the case window)
    ("exec_dyn_link", 2,
     ["[LDSO-RELOC]", "[DYN-T2]"], None, None),
    ("exec_dyn_link_missing", 1, None, "[LDSO-ERR-OPEN]", None),
    ("exec_dyn_link_gnuabi", 0, None, None, "[LDSO-"),
    ("exec_dyn_link_baddyn", 1, None, "[LDSO-ERR-DYN]", None),
    # T3: the shared-libc chain — one ld.so exec that maps libc.so
    # file-backed; the fixture's own markers must follow, in order,
    # and any FAIL marker anywhere in the window is a failure.
    ("exec_dyn_libc", 1,
     ["[LDSO-RELOC]", "[DYNLIBC-MAPS-OK]", "[DYNLIBC-OK]"],
     None, ("[DYNLIBC-FAIL", "[DYNLIBC-MAPS-FAIL")),
    ("exec_dyn_hole", 1,
     ["[LDSO-RELOC]", "[DYNHOLE-OK]"],
     None, ("[DYNHOLE-FAIL",)),
    # The knob payload: date's own stdout line (+%Y) is the output
    # evidence — a four-digit year on one line of the window.
    ("exec_date_dyn", 1,
     ["[LDSO-RELOC]"],
     None, None,
     r"^[0-9]{4}\s*$"),
)


def _check_ldso_serial_windows(output: str, requested_case) -> bool:
    """Per-case serial evidence for the T2 dynamic-link cases.

    Line-based (splitlines normalizes LF and CRLF), so a CRLF-mangled
    log cannot make a window lookup silently skip.  Each case window
    spans from its BEGIN record to the SAME id's PASS/FAIL/SKIP
    terminal ([TEST] END only appears at suite end); a case that
    opened without a terminal is a failure, not a skip.  Inside a
    window, ld.so output is split into per-exec groups at every
    [LDSO-ENTER] line and every group must satisfy the case's rules —
    exec_dyn_link drives two execs and each one must show its own
    [LDSO-RELOC] before [DYN-T2]."""
    lines = output.splitlines()
    for rule in T2_SERIAL_CASES:
        cid, exec_count, ordered, required, forbidden = rule[:5]
        out_regex = rule[5] if len(rule) > 5 else None
        begin = f"[TEST] BEGIN {cid}"
        try:
            bidx = next(i for i, ln in enumerate(lines)
                        if ln.strip() == begin)
        except StopIteration:
            # Case did not run in this invocation (SYSTEST_CASE filter
            # or suite drift): nothing to gate here.  A full-table run
            # that lost a case already failed parse_v1 above.
            continue
        if requested_case is not None and requested_case != cid:
            continue

        term_re = re.compile(
            rf"\[TEST\] (?:PASS|FAIL|SKIP) {re.escape(cid)}(?:\s|$)")
        tidx = None
        for i in range(bidx + 1, len(lines)):
            if term_re.match(lines[i].strip()):
                tidx = i
                break
        if tidx is None:
            print(f"FAIL: serial window {cid}: no terminal record")
            return False
        window = lines[bidx + 1:tidx]

        forbidden_prefixes =             (forbidden,) if isinstance(forbidden, str) else forbidden
        if forbidden_prefixes is not None and                 any(pfx in ln for ln in window for pfx in forbidden_prefixes):
            print(f"FAIL: serial window {cid}: contains "
                  f"{forbidden_prefixes!r} (the interpreter or fixture "
                  f"reported a failure)")
            return False

        # Split the window into per-exec groups at each [LDSO-ENTER].
        # Guest noise before the first ENTER (fork banners, diagnostics)
        # belongs to no group.
        groups: list[list[str]] = []
        current: list[str] | None = None
        for ln in window:
            if ln.strip() == "[LDSO-ENTER]":
                if current is not None:
                    groups.append(current)
                current = [ln]
            elif current is not None:
                current.append(ln)
        if current is not None:
            groups.append(current)

        if len(groups) != exec_count:
            print(f"FAIL: serial window {cid}: {len(groups)} ld.so exec "
                  f"group(s), expected {exec_count}")
            for gi, group in enumerate(groups):
                head = " | ".join(ln.strip() for ln in group[:4])
                print(f"      group #{gi + 1}: {head}")
            return False

        for gi, group in enumerate(groups):
            if ordered:
                pos = 0
                for marker in ordered:
                    at = next((k for k in range(pos, len(group))
                               if marker in group[k]), -1)
                    if at < 0:
                        print(f"FAIL: serial window {cid} exec #{gi + 1}: "
                              f"{marker!r} missing or out of order")
                        return False
                    pos = at + 1
            if required is not None and not any(required in ln
                                                for ln in group):
                print(f"FAIL: serial window {cid} exec #{gi + 1}: "
                      f"missing {required!r} (failure path not evidenced)")
                return False
            if out_regex is not None and \
                    not any(re.match(out_regex, ln.strip())
                            for ln in group):
                print(f"FAIL: serial window {cid} exec #{gi + 1}: no line "
                      f"matches {out_regex!r} (program stdout missing)")
                return False
    return True


def test_inittab_phase(tester):
    """Verify inittab phase dispatch order and error handling."""
    tester.start_qemu()

    # Wait for the last phase marker. Since SYSINIT and WAIT block
    # before ONCE runs, all three markers must be present by this point.
    buf = tester.read_until("ONCE_DONE", timeout=30)
    if not buf:
        print("FAIL: phase markers not found")
        return False

    # Assert order: SYSINIT_DONE before WAIT_DONE before ONCE_DONE.
    # read_until() re-reads the log from the start each call, so
    # sequential calls only check existence. Single-regex on the
    # returned buffer proves the sequence.
    if not re.search(r'SYSINIT_DONE.*WAIT_DONE.*ONCE_DONE', buf, re.DOTALL):
        print("FAIL: phase dispatch out of order")
        return False

    # Wait for terminal shell prompt
    prompt = tester.read_until("# ", timeout=15)
    if not prompt:
        print("FAIL: terminal not started")
        return False

    # Assert malformed-line warnings are present in the buffer
    if "unknown action 'unknown_action'" not in buf:
        print("FAIL: missing 'unknown action' warning")
        return False
    if "too many fields" not in buf:
        print("FAIL: missing 'too many fields' warning")
        return False

    # 1-second observation window (spec §5.3): a kernel panic that
    # arrives within observe(1) after the phase checks is a late fault
    # and FAILs the run even though every phase marker was present.
    if _observe_panic(tester):
        return False

    print("PASS: phase dispatch order verified, error paths exercised")
    return True


class _EchoTCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        while True:
            data = self.request.recv(4096)
            if not data:
                return
            delay_ms = self.server.echo_delay_ms
            if delay_ms:
                time.sleep(delay_ms / 1000.0)
            self.request.sendall(data)


class _HalfCloseTCPHandler(socketserver.BaseRequestHandler):
    """Answers only AFTER the client half-closed its write side.

    The guest's shutdown case sends a request, calls shutdown(fd,
    SHUT_WR) and then waits for the answer.  This server therefore
    reads until the EOF that the half-close produces and only then
    sends the fixed confirmation: a response that arrives after the
    client's own SHUT_WR is exactly what proves the half-close worked
    and that the read side stayed open.

    The read deadline keeps a client that never half-closes from
    holding the handler (and its thread) forever.
    """

    CONFIRMATION = b"OS01-SHUTDOWN-OK\n"
    READ_DEADLINE_S = 10

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        try:
            while True:
                data = self.request.recv(4096)
                if not data:
                    break            # EOF: the client half-closed
        except (socket.timeout, OSError):
            # No EOF within the deadline: the client never half-closed.
            # Answer nothing, so the guest's read times out and the
            # case FAILs.
            return
        try:
            self.request.sendall(self.CONFIRMATION)
        except OSError:
            pass


class _PayloadHTTPHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        payload = b"OS01 network test\n"
        if self.path != "/payload":
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, format, *args):
        pass


class _CoordTCPHandler(socketserver.BaseRequestHandler):
    """Coordination endpoint for sock_eintr and sock_masked.

    Starts silent so a blocking read() can be interrupted by SIGALRM.
    Replies with COORD_REPLY only after receiving COORD_REQ_TOKEN or
    (after a short delay) COORD_DELAY_TOKEN.
    """

    REQ_TOKEN = b"OS01-COORD-REQ\n"
    DELAY_TOKEN = b"OS01-COORD-DELAY\n"
    REPLY = b"OS01-COORD-OK\n"
    READ_DEADLINE_S = 15

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        buf = b""
        try:
            while b"\n" not in buf:
                data = self.request.recv(1024)
                if not data:
                    return
                buf += data
        except (socket.timeout, OSError):
            return
        line = buf.split(b"\n", 1)[0] + b"\n"
        if line == self.DELAY_TOKEN:
            self.server.stop_event.wait(0.25)
        elif line != self.REQ_TOKEN:
            return
        try:
            self.request.sendall(self.REPLY)
        except OSError:
            pass


class _StalledHTTPHandler(socketserver.BaseRequestHandler):
    """Stalled HTTP server on 18081: records request, never sends headers or closes."""

    READ_DEADLINE_S = 15

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        buf = b""
        try:
            while b"\r\n\r\n" not in buf:
                data = self.request.recv(4096)
                if not data:
                    return
                buf += data
                if len(buf) > 16384:
                    break
        except (socket.timeout, OSError):
            return
        if b"\r\n\r\n" in buf:
            self.server.requested_event.set()
            self.server.stop_event.wait()


class _ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True


class NetworkServices:
    """Deterministic host endpoints reachable from QEMU as 10.0.2.2."""
    def __init__(self):
        self.stop_event = threading.Event()
        self.stalled_http_requested = threading.Event()
        self.servers = []
        self.threads = []
        self.udp_socket = None
        self.tcp_echo_delay_ms = int(os.environ.get("OS01_TCP_ECHO_DELAY_MS", "0"))
        if self.tcp_echo_delay_ms < 0:
            raise ValueError("OS01_TCP_ECHO_DELAY_MS must be non-negative")

    def start(self):
        endpoints = [
            (10002, _EchoTCPHandler),
            (10003, _HalfCloseTCPHandler),
            (10004, _CoordTCPHandler),
            (18080, _PayloadHTTPHandler),
            (18081, _StalledHTTPHandler),
        ]
        for port, handler in endpoints:
            server = _ReusableTCPServer(("127.0.0.1", port), handler)
            server.stop_event = self.stop_event
            server.requested_event = self.stalled_http_requested
            if port == 10002:
                server.echo_delay_ms = self.tcp_echo_delay_ms
            else:
                server.echo_delay_ms = 0
            self.servers.append(server)
            server.daemon_threads = True
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            self.threads.append(thread)

        import socket
        self.udp_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.udp_socket.bind(("127.0.0.1", 10001))
        self.udp_socket.settimeout(0.25)

        def udp_echo():
            while not self.stop_event.is_set():
                try:
                    data, peer = self.udp_socket.recvfrom(4096)
                    self.udp_socket.sendto(data, peer)
                except socket.timeout:
                    continue
                except OSError:
                    break

        thread = threading.Thread(target=udp_echo, daemon=True)
        thread.start()
        self.threads.append(thread)

    def connect_accept(self, port, timeout=5.0):
        return socket.create_connection(("127.0.0.1", port), timeout=timeout)

    def close(self):
        self.stop_event.set()
        if self.udp_socket:
            self.udp_socket.close()
        for server in self.servers:
            server.shutdown()
            server.server_close()
        for thread in self.threads:
            thread.join(timeout=2)


def test_network(tester):
    """Exercise DHCP, UDP, DNS, TCP, socket signal recovery, and wget through QEMU user networking."""
    services = NetworkServices()
    accept_conn = None
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            accept_host_port = s.getsockname()[1]

        services.start()
        deadline = time.monotonic() + (tester.timeout or 45)
        tester.start_qemu(
            network=True,
            net_hostfwd=f"tcp:127.0.0.1:{accept_host_port}-:10005",
        )

        remaining = max(0.1, deadline - time.monotonic())
        if not tester.read_until("[NET TEST] accept_ready", timeout=remaining):
            print("FAIL: network test did not emit accept_ready")
            return False

        remaining = max(0.5, deadline - time.monotonic())
        accept_conn = services.connect_accept(accept_host_port, timeout=min(5.0, remaining))

        remaining = max(0.1, deadline - time.monotonic())
        output = tester.read_until("[NET TEST] RESULT:", timeout=remaining)
        if not output:
            print("FAIL: network test did not complete")
            return False

        time.sleep(1)
        output = tester._read_available().decode('utf-8', errors='replace')
        # 1-second observation window (spec §5.3): a kernel panic in
        # the post-RESULT tail FAILs the run.
        if _observe_panic(tester):
            return False
        # Anchor the RESULT on THIS run's own start evidence: nettest
        # performs a DHCP handshake (``[NET TEST] DHCP: PASS``) before
        # it prints the RESULT summary, so the current run's output up
        # to the RESULT must carry the DHCP evidence.  A historical
        # generic ``PASS:`` line replayed from a previous run (the old
        # adapter's marker) has no DHCP evidence, so accepting its
        # stale ``RESULT: 6 passed`` would be a false green.
        if "DHCP" not in output:
            print("FAIL: network RESULT without current-run DHCP evidence "
                  "(stale/foreign output)")
            return False
        match = re.search(r'\[NET TEST\] RESULT:\s*(\d+)\s*passed,\s*(\d+)\s*failed', output)
        if not match:
            print("FAIL: could not parse network result")
            return False
        passed, failed = int(match.group(1)), int(match.group(2))
        # Explicit PASS markers must sit between this run's DHCP evidence
        # and this run's RESULT summary.
        dhcp_at = output.find("DHCP")
        result_at = output.find("[NET TEST] RESULT:")
        required_markers = (
            "[NET TEST] shutdown: PASS",
            "[NET TEST] sock_eintr: PASS",
            "[NET TEST] sock_accept_eintr: PASS",
            "[NET TEST] sock_masked: PASS",
            "[NET TEST] wget_stalled: PASS",
        )
        for marker in required_markers:
            pos = output.find(marker)
            if pos < 0 or result_at < 0 or not (dhcp_at < pos < result_at):
                print(f"FAIL: network RESULT without this run's {marker} marker "
                      "(missing case or stale/foreign output)")
                return False
        if not services.stalled_http_requested.is_set():
            print("FAIL: stalled HTTP endpoint did not receive a full request in this run")
            return False
        timeout_msg_at = output.find("download timed out")
        if timeout_msg_at < 0 or not (dhcp_at < timeout_msg_at < result_at):
            print("FAIL: wget_stalled did not emit 'download timed out' in this run")
            return False
        if failed:
            print(f"FAIL: network regression: {passed} passed, {failed} failed")
            return False
        if passed != 11:
            print(f"FAIL: network regression: {passed} passed, {failed} failed")
            return False
        print("PASS: DHCP, UDP, DNS, TCP, shutdown, wget, socket_exit, "
              "sock_eintr, sock_accept_eintr, sock_masked, and wget_stalled")
        return True
    finally:
        if accept_conn is not None:
            try:
                accept_conn.close()
            except OSError:
                pass
        services.close()


def test_gfx(tester):
    """Ring-3 gfx E2E (Task 5 of the 2D graphics API plan + Task 8 acceptance).

    The caller (``main()`` -> ``test_gfx`` dispatch) is responsible
    for invoking ``tester.start_qemu(serial_stdio=True)`` BEFORE this
    function runs (the gfx suite uses the same ``TestRunner`` instance
    as the other suites, and ``main()`` does not pre-start QEMU).
    This function is the shell-side flow: wait for the BusyBox ``#``
    prompt, then run ``/bin/test_gfx`` (the full-screen view E2E)
    AND ``/bin/tetris smoke`` (one-shot full-screen render+present).
    Both must print their PASS markers; either failure aborts the
    suite with FAIL.

    The test programs run the substantive assertion logic.  This
    runner is just the transport + marker gate, by design.

    On success, each binary prints exactly one PASS line; on any
    failure the binary prints a ``FAIL: <reason>`` line with the
    same prefix and exits non-zero.  We treat any non-PASS outcome
    as failure (including timeouts).
    """
    # If the caller forgot to start QEMU, we start it here too — but
    # only if no proc exists.  Calling start_qemu twice would clobber
    # the serial log file the first invocation already opened.
    if not tester.process:
        tester.start_qemu(serial_stdio=True)

    # Wait for the BusyBox ash prompt.  read_until() matches on the
    # serial log file (the tee side of the stdio pipe), so a normal
    # boot + login + ash start all complete before this returns.
    # The TestRunner already owns the timeout budget; we honour it
    # for both the prompt and the marker so the runner's deadline is
    # visible to the test (and so unit tests can shorten it).
    prompt = tester.read_until("# ", timeout=tester.timeout)
    if not prompt:
        print("FAIL: gfx runner never saw the shell prompt")
        return False

    # ── Step 0: /bin/busybox static PIE applet smoke ─────────
    # Verify a real BusyBox applet executes under static PIE and emits
    # the assembled marker on its own line (ignoring command echo).
    tester.send_line("/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK")
    pie_re = re.compile(r"(?:^|\n)OS01-PIE-APPLET-OK\r?\n")
    passed = tester.read_until(pie_re, timeout=tester.timeout)
    if passed is None:
        print("FAIL: /bin/busybox printf did not produce standalone OS01-PIE-APPLET-OK line")
        return False
    print("PASS: OS01-PIE-APPLET-OK line observed")

    # ── Step A: /bin/test_gfx — full-screen view E2E ───────
    # Task 5 of the 2D graphics API plan, extended by Task 8 to
    # use the actual framebuffer dimensions and assert a >= 5.18
    # MB pixels buffer + heap headroom.
    tester.send_line("/bin/test_gfx")

    passed = tester.read_until("[GFX TEST] PASS", timeout=tester.timeout)
    if passed is None:
        # Drain a moment so a slow FAIL line still makes it into the
        # log before we report the cause.
        time.sleep(1)
        log = tester._read_available().decode('utf-8', errors='replace')
        marker_re = re.compile(r"\[GFX TEST\][^\n]*")
        m = marker_re.search(log)
        print(f"FAIL: /bin/test_gfx did not produce PASS marker "
              f"(last test marker: {m.group(0) if m else '<none>'!r})")
        return False
    print("PASS: [GFX TEST] PASS marker observed")

    # ── Step B: /bin/tetris smoke — one-shot full-screen E2E ─
    # Task 8 of the user-heap/ELF-isolation plan: a non-interactive
    # tetris path that allocates the same full-screen pixels buffer,
    # performs one real render and present, then prints
    # ``[TETRIS] SMOKE PASS`` and exits cleanly.  The marker must
    # reach stdout / the serial port unmodified, so the smoke path
    # intentionally bypasses the alt-screen terminal mode.
    tester.send_line("/bin/tetris smoke")

    passed = tester.read_until("[TETRIS] SMOKE PASS", timeout=tester.timeout)
    if passed is None:
        time.sleep(1)
        log = tester._read_available().decode('utf-8', errors='replace')
        marker_re = re.compile(r"\[TETRIS\][^\n]*")
        m = marker_re.search(log)
        print(f"FAIL: /bin/tetris smoke did not produce SMOKE PASS marker "
              f"(last test marker: {m.group(0) if m else '<none>'!r})")
        return False
    print("PASS: [TETRIS] SMOKE PASS marker observed")

    # ── Step C: /bin/test_terminal_screen — visual screen E2E ─
    tester.send_line("/bin/test_terminal_screen")

    passed = tester.read_until("[TERM SCREEN TEST] PASS", timeout=tester.timeout)
    if passed is None:
        time.sleep(1)
        log = tester._read_available().decode('utf-8', errors='replace')
        marker_re = re.compile(r"\[TERM SCREEN TEST\][^\n]*")
        m = marker_re.search(log)
        print(f"FAIL: /bin/test_terminal_screen did not produce PASS marker "
              f"(last test marker: {m.group(0) if m else '<none>'!r})")
        return False
    print("PASS: [TERM SCREEN TEST] PASS marker observed")

    # ── Step D: /bin/desktop smoke — GUI desktop smoke E2E ─
    tester.send_line("/bin/desktop smoke")

    passed = tester.read_until("[DESKTOP] SMOKE PASS", timeout=tester.timeout)
    if passed is None:
        time.sleep(1)
        log = tester._read_available().decode('utf-8', errors='replace')
        marker_re = re.compile(r"\[DESKTOP\][^\n]*")
        m = marker_re.search(log)
        print(f"FAIL: /bin/desktop smoke did not produce SMOKE PASS marker "
              f"(last test marker: {m.group(0) if m else '<none>'!r})")
        return False
    print("PASS: [DESKTOP] SMOKE PASS marker observed")
    # 1-second observation window (spec §5.3): a kernel panic in the
    # post-completion tail FAILs the run.
    if _observe_panic(tester):
        return False
    return True


def main():
    parser = argparse.ArgumentParser(description="OS01 test runner")
    parser.add_argument("--disk", default=DISK_IMG, help="Disk image to test")
    parser.add_argument("--timeout", type=int, default=TIMEOUT, help="Timeout in seconds")
    parser.add_argument("test_name", nargs="?", default="boot", help="Test to run")
    args = parser.parse_args()
    args.serial_case = os.environ.get("OS01_QEMU_CASE")

    tester = TestRunner(args.disk, args.timeout, suite=args.serial_case or args.test_name)

    # ``result`` is assigned only inside the branches below; initialize it
    # so ``finally`` never sees an unbound name if a suite function raises
    # (spec §6.2: an internal/launch error is an ERROR — exit 2, not 1).
    result = None
    error = None
    interrupted = False
    try:
        if args.serial_case:
            from qemutests.harness.serial_case import judge_serial, load_case

            case = load_case(_ROOT, args.test_name, args.serial_case)
            tester.start_qemu(serial_stdio=True)
            reasons = judge_serial(tester.process, case)
            args.serial_errors = reasons
            for reason in reasons:
                print(f"FAIL: {reason}")
            if not reasons:
                print(f"PASS: {args.serial_case}")
            result = not reasons
        elif args.test_name == "boot" or args.test_name == "phase-0":
            result = test_boot(tester)
        elif args.test_name == "dynamic-smp":
            from qemutests.dynamic_smp_test import test_dynamic_smp
            result = test_dynamic_smp(tester)
        elif args.test_name == "dynamic-smp-product":
            result = test_dynamic_smp_product(tester)
        elif args.test_name == "systest":
            result = test_systest(tester)
        elif args.test_name == "inittab-phase":
            result = test_inittab_phase(tester)
        elif args.test_name == "network":
            result = test_network(tester)
        elif args.test_name == "gfx":
            result = test_gfx(tester)
        elif args.test_name == "gfx-present-ab":
            tester.start_qemu(serial_stdio=True)
            result = bool(tester.read_until("# ", timeout=tester.timeout))
            if result:
                tester.send_line("/bin/test_gfx --present-ab")
                marker = tester.read_until(
                    re.compile(r"\[FB AB\] PASS|\[GFX TEST\] FAIL:[^\r\n]+[\r\n]"),
                    timeout=tester.timeout,
                )
                result = marker is not None and marker.group(0) == "[FB AB] PASS"
                if marker is not None and not result:
                    print(marker.group(0).rstrip())
            print("PASS: gfx-present-ab" if result else "FAIL: gfx-present-ab")
        elif args.test_name == "resolution":
            # Imported lazily: test_resolution_switcher.py has no import-time
            # OVMF/QEMU coupling, but keeping the import here mirrors the
            # other suites and avoids a circular import at module load.
            from test_resolution_switcher import test_resolution
            result = test_resolution(tester)
        elif args.test_name == "monitor":
            # The monitor suite (monitor plan Task 9) runs the 1/2/8-core
            # matrix with its own QEMU launches (serial stdio), mirroring the
            # resolution suite: the dispatcher entry ignores the pre-built
            # TestRunner and mints its own ProcessSessions per core count.
            # Imported lazily to avoid import-time OVMF/QEMU coupling.
            from qemutests.monitor_test import test_monitor
            result = test_monitor(tester)
        elif args.test_name == "terminal-present":
            # Task 6 of the partial-present plan: single-suite QEMU driver
            # that combines the new GFX_PRESENT_RECT surface protocol with a
            # >=30 s steady-state monitor window, gating the spec §8 byte /
            # ns / window / failed_prefix / idle-window rules against the
            # Task-3 baseline manifest.  Imported lazily to mirror the
            # monitor / resolution dispatch shape.
            from qemutests.terminal_present_test import test_terminal_present
            result = test_terminal_present(tester)
        elif args.test_name == "gui":
            # Task 7 of GUI-1 plan: GUI QEMU suite (LVGL platform backend,
            # smoke, normal exit, wait quit, busy owner, killed owner, fatal owner)
            # across SMP 1 and 2 matrix with QMP screendumps.
            from qemutests.gui_test import test_gui
            result = test_gui(tester)
        elif args.test_name == "gui-desktop":
            # Task 7 of GUI-3 plan: the Material desktop suite — offscreen
            # smoke, the desktop taking over the display, real PS/2 key
            # events (Tab / Enter / Esc) driving an app open and close,
            # and a clean kill — across the SMP 1 and 2 matrix with QMP
            # screendumps.  Imported lazily to mirror the gui dispatch.
            from qemutests.gui_desktop_test import test_gui_desktop
            result = test_gui_desktop(tester)
        elif args.test_name == "arch10-capacity":
            from qemutests.arch10_capacity import test_arch10_capacity
            result = test_arch10_capacity(tester)
        elif args.test_name == "arch6-fsstress":
            from qemutests.arch6_fsstress import test_arch6_fsstress
            result = test_arch6_fsstress(tester)
        elif args.test_name == "doom":
            from qemutests.doom_test import test_doom
            result = test_doom(tester)
        else:
            print(f"Unknown test: {args.test_name}")
            result = False
    except KeyboardInterrupt:
        # Ctrl-C is its own outcome (spec §6.2): archive status="ERROR"
        # and exit 130, matching the four other runners
        # (run_hosttests.py / run_static_audit.py / run_kernel_selftest.py /
        # x86_64_systest_repeat.py).  Without this handler CPython exited
        # 130 while the archive recorded FAIL/1 — the two signals disagreed.
        interrupted = True
    except Exception as exc:  # noqa: BLE001 — surfaced below as ERROR/exit 2
        # A raising suite (e.g. a real QEMU launch OSError) is an ERROR:
        # capture it so the finally block still writes result.json and the
        # process exits 2 instead of masking the exception with a NameError.
        error = exc
    finally:
        # Capture the session BEFORE ``cleanup()`` nulls ``tester.process``.
        # ``cleanup()`` reaps the child (populating the real ``returncode``
        # and, when it had to terminate a live child, ``stopped_by_runner``),
        # so the process evidence must be read from this reference after the
        # cleanup and before it becomes unreachable — otherwise every report
        # records an empty argv and a null child exit (spec §7.2).
        session = tester.process
        tester.cleanup()
        _write_run_report(
            tester, args, result, error=error, session=session,
            interrupted=interrupted,
        )
        if args.serial_case and tester.run_archive is not None:
            print(f"QEMU archive: {tester.run_archive.run_dir}")

    if interrupted:
        sys.exit(130)
    if error is not None:
        traceback.print_exception(type(error), error, error.__traceback__)
        sys.exit(2)
    sys.exit(0 if result else 1)


def _write_run_report(tester, args, result, error=None, session=None,
                      interrupted=False):
    """Persist a RunReport to ``tester.run_archive`` if one was created.

    ``session`` is the ProcessSession captured before ``cleanup()``;
    its argv, returncode and controlled-stop flag are the process
    evidence spec §7.2 requires.

    Best-effort: an ArchiveWriteError is logged but does not change
    the test exit code (the suite itself owns pass/fail; the archive
    is for forensics only)."""
    archive = getattr(tester, "run_archive", None)
    if archive is None or RunReport is None:
        return
    import subprocess as _sp
    from datetime import datetime, timezone
    try:
        # Best-effort git revision / dirty flag.
        git_rev = "unknown"
        git_dirty = False
        try:
            r = _sp.run(
                ["git", "rev-parse", "HEAD"],
                cwd=Path(__file__).resolve().parents[1],
                capture_output=True, text=True, timeout=5,
            )
            if r.returncode == 0 and r.stdout.strip():
                git_rev = r.stdout.strip()
            d = _sp.run(
                ["git", "status", "--porcelain"],
                cwd=Path(__file__).resolve().parents[1],
                capture_output=True, text=True, timeout=5,
            )
            if d.returncode == 0:
                git_dirty = bool(d.stdout.strip())
        except (OSError, _sp.TimeoutExpired):
            pass
        # Input-image hash pair (spec §7.2): ``before`` was captured in
        # start_qemu before QEMU could write the disk; ``after`` is taken
        # now.  A difference means the run mutated its input image.
        img_path = Path(tester.disk_img) if tester.disk_img else None
        img_sha_before = getattr(tester, "_image_sha_before", None)
        img_sha_after = _sha256_path(img_path) if img_path else None
        # Wall-clock duration measured from launch.
        started = getattr(tester, "_started_monotonic", None)
        duration_s = (
            max(0.0, time.monotonic() - started) if started else 0.0
        )
        # Compose the report.
        report = RunReport(
            schema_version=1,
            run_id=archive.run_dir.name,
            git_revision=git_rev,
            git_dirty=git_dirty,
            profile=os.environ.get("OS01_PROFILE", "default"),
            suite=getattr(args, "serial_case", None) or args.test_name,
            request=None,
            declared_ids=None,
            observed_ids=None,
            argv=list(session.argv) if session is not None else [],
            cpu_count=int(getattr(tester, "_effective_smp", "1") or 1),
            memory_mib=512,
            tool_versions={},
            firmware_path=OVMF_FIRMWARE,
            firmware_sha256_before=None,
            firmware_sha256_after=None,
            image_path=str(img_path) if img_path else None,
            image_sha256_before=img_sha_before,
            image_sha256_after=img_sha_after,
            utc_started_at=datetime.now(timezone.utc).isoformat(),
            duration_s=duration_s,
            runner_exit_code=(
                130 if interrupted
                else (2 if error is not None else (0 if result else 1))
            ),
            child_exit_code=(
                session.returncode if session is not None else None
            ),
            stopped_by_runner=bool(
                session is not None and session.stopped_by_runner
            ),
            status=(
                "ERROR" if (error is not None or interrupted)
                else ("PASS" if result else "FAIL")
            ),
            # Each invocation reports its aggregate verdict. Serial checks
            # can also attach diagnostics for that verdict.
            count_unit="suite",
            outcomes=([{"errors": args.serial_errors}]
                      if hasattr(args, "serial_errors") else []),
            stdout_log=str(archive.run_dir / "stdout.log"),
            stderr_log=str(archive.run_dir / "stderr.log"),
        )
        archive.write(report)
        try:
            from qemutests.harness.timing import write_timings
            write_timings(
                archive.run_dir,
                report.run_id,
                phases_s={
                    "metadata": 0.001,
                    "build": None,
                    "process": duration_s,
                    "archive": 0.001,
                },
            )
        except Exception:
            pass
    except Exception as exc:
        print(f"[run_test] warning: failed to write RunReport: {exc}")


if __name__ == "__main__":
    main()
