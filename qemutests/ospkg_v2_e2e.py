#!/usr/bin/env python3
"""OS01 ospkg v2 QEMU end-to-end verification (preinstalled / uninstalled).

Called through qemutests/ospkg_e2e.py --mode v2.  Each case runs on a private
copy of one of the two prepared writable disk images; the prepared source
images are hashed before/after the suite and must remain unchanged.  All logs
and scratch images live under <work-dir>/run-<UTC>-<pid>/ and are retained.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import traceback
from contextlib import contextmanager
from datetime import datetime, timezone
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.harness.disk_inspect import (  # noqa: E402
    check_ext2_fsck,
    extract_ext2_partition,
    find_e2fsprogs_tool,
    splice_ext2_partition,
)
from qemutests.boot_suite import write_suite_report  # noqa: E402
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402
from tools.pkg import release as pkg_release  # noqa: E402
from tools.pkg import signing as pkg_signing  # noqa: E402

LOCAL_REPO = "/opt/ospkg-v2/repo"
SQLITE3_VERSION = "3.55.0"
SENTINEL_LOG = "/ospkg-v2-sentinel.log"
DB_PATH = "/var/lib/pkg/installed.db"
TXN_PATH = "/var/lib/pkg/state/txn.log"
REBOOT_PENDING_PATH = "/var/lib/pkg/state/reboot_pending"
FILES_SQLITE_PATH = "/var/lib/pkg/files/sqlite3.list"
BACKUP_SQLITE_PATH = "/var/lib/pkg/backup/sqlite3.prev/rootfs/bin/sqlite3"
CORRUPT_BYTES = b"CORRUPTED-OSPKG-BACKUP-EVIDENCE\n"

FATAL_RE = re.compile(r"(\bFATAL\b|\bPANIC\b|\bOops\b|kernel panic)", re.I)
RECOVERY_MARKER = "ospkg: recovering incomplete transaction"
SENTINEL_LINE_RE = re.compile(
    r"^OSPKG-V2-SENTINEL boot_id=(\S+) txn=(\S+) sqlite3=(\S+) "
    r"db_sqlite=(\S+) files_sqlite=(\S+) reboot_pending=(\S+)\s*$"
)
AARCH64_EXTRA = (
    "-global", "virtio-mmio.force-legacy=off",
    "-device", "virtio-net-device,netdev=net0",
    "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
)
X86_NET_EXTRA = (
    "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
    "-device", "e1000,netdev=net0",
)
REPO_CONF_PATH = "/etc/ospkg/repo.conf"
TRUST_TEST_PATH = _ROOT / "config" / "ospkg" / "trust-test.json"
RELEASE_POLICY_PATH = _ROOT / "config" / "ospkg" / "release-policy.json"
DEFAULT_TIMEOUT_SECONDS = 180.0


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def clone_disk(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    res = subprocess.run(
        ["cp", "--reflink=auto", str(src), str(dst)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    if res.returncode != 0:
        shutil.copy2(src, dst)


class DiskView:
    """Offline ext2 view backed by one extracted partition slice."""

    def __init__(self, image: Path, work_dir: Path, tag: str) -> None:
        self.image = Path(image)
        self.dir = Path(work_dir)
        self.dir.mkdir(parents=True, exist_ok=True)
        self.slice = self.dir / (tag + ".ext2.slice")
        self.debugfs = find_e2fsprogs_tool("debugfs")
        _, self.offset, _length = extract_ext2_partition(self.image, self.slice)

    def close(self) -> None:
        try:
            self.slice.unlink(missing_ok=True)
        except OSError:
            pass

    def _debugfs(self, args: list[str]) -> subprocess.CompletedProcess:
        return subprocess.run(
            [self.debugfs, *args, str(self.slice)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

    def exists(self, guest_path: str) -> bool:
        res = self._debugfs(["-R", "stat " + guest_path])
        out = (res.stdout or "") + (res.stderr or "")
        if "File not found" in out:
            return False
        return "Inode:" in out

    def read(self, guest_path: str) -> bytes | None:
        if not self.exists(guest_path):
            return None
        tmp = self.dir / f"dump-{os.getpid()}-{time.monotonic_ns()}"
        try:
            res = self._debugfs(["-R", f"dump {guest_path} {tmp}"])
            if res.returncode != 0 or not tmp.is_file():
                return None
            return tmp.read_bytes()
        finally:
            tmp.unlink(missing_ok=True)

    def read_text(self, guest_path: str) -> str | None:
        data = self.read(guest_path)
        if data is None:
            return None
        return data.decode("utf-8", errors="replace")

    def write(self, guest_path: str, data: bytes) -> None:
        tmp = self.dir / f"write-{os.getpid()}-{time.monotonic_ns()}"
        tmp.write_bytes(data)
        try:
            self._debugfs(["-w", "-R", "rm " + guest_path])
            res = self._debugfs(["-w", "-R", f"write {tmp} {guest_path}"])
            out = (res.stdout or "") + (res.stderr or "")
            if res.returncode != 0 or "File not found" in out:
                raise RuntimeError(f"debugfs write {guest_path} failed: {out}")
            if not self.exists(guest_path):
                raise RuntimeError(f"debugfs write {guest_path}: path missing after write")
        finally:
            tmp.unlink(missing_ok=True)
        splice_ext2_partition(self.image, self.slice, self.offset)


@contextmanager
def disk_view(image: Path, work_dir: Path, tag: str):
    view = DiskView(image, work_dir, tag)
    try:
        yield view
    finally:
        view.close()


def parse_sentinel_text(text: str) -> list[dict[str, str]]:
    entries: list[dict[str, str]] = []
    for raw in text.replace("\r", "").splitlines():
        line = raw.strip()
        m = SENTINEL_LINE_RE.match(line)
        if not m:
            continue
        entries.append(
            {
                "boot_id": m.group(1),
                "txn": m.group(2),
                "sqlite3": m.group(3),
                "db_sqlite": m.group(4),
                "files_sqlite": m.group(5),
                "reboot_pending": m.group(6),
            }
        )
    return entries


def parse_txn_text(text: str | None) -> dict[str, str] | None:
    if text is None:
        return None
    kv: dict[str, str] = {}
    for line in text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            kv[key] = value
    return kv


def db_entry_line(view: DiskView, name: str) -> str | None:
    text = view.read_text(DB_PATH)
    if text is None:
        return None
    for line in text.splitlines():
        if line.startswith(name + "\t"):
            return line
    return None


def file_list_paths(data: bytes | None) -> set[str]:
    if data is None:
        return set()
    paths: set[str] = set()
    for raw in data.decode("utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        if fields[0] in ("file", "symlink") and len(fields) >= 3:
            paths.add(fields[2])
        elif len(fields) == 2:
            paths.add(fields[1])
    return paths


def clean_output(text: str) -> str:
    lines: list[str] = []
    for raw in text.replace("\r", "").splitlines():
        if "__v2rc=$?" in raw and "printf" in raw:
            continue
        if re.fullmatch(r"__OSPKG_V2_MARK_\d+__\d+", raw.strip()):
            continue
        if raw.strip() in ("#", "# "):
            continue
        lines.append(raw)
    return "\n".join(lines)


class Guest:
    def __init__(self, profile: MachineProfile, run_dir: Path, timeout: float, arch: str) -> None:
        self.arch = arch
        self.sess = MachineSession(profile, run_dir=run_dir, timeout_s=timeout)
        self.seq = 0

    def __enter__(self) -> "Guest":
        self.sess.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.sess.close()

    def _send_line(self, line: str) -> None:
        data = line.encode("utf-8")
        chunk = 8 if self.arch == "aarch64" else 16
        delay = 0.05 if self.arch == "aarch64" else 0.01
        for i in range(0, len(data), chunk):
            self.sess.send(data[i:i + chunk])
            time.sleep(delay)

    def wait_boot(self) -> str:
        def pred(w: str) -> bool:
            if FATAL_RE.search(w):
                return True
            has_shell = (
                "built-in shell (ash)" in w
                or "entering supervision loop" in w
            )
            return (
                has_shell
                and "# " in w
                and "OSPKG-V2-SENTINEL" in w
            )

        w = self.sess.wait_for(pred)
        if not w:
            raise AssertionError(
                "normal boot timeout; serial tail:\n" + self.sess.text[-2500:]
            )
        if FATAL_RE.search(w):
            raise AssertionError("fatal serial output during boot:\n" + w[-1800:])
        return w

    def wait_maintenance(self) -> str:
        def pred(w: str) -> bool:
            if FATAL_RE.search(w):
                return True
            return "entering BusyBox maintenance shell" in w and "# " in w

        w = self.sess.wait_for(pred)
        if not w:
            raise AssertionError(
                "maintenance shell timeout; serial tail:\n" + self.sess.text[-2500:]
            )
        if FATAL_RE.search(w):
            raise AssertionError("fatal serial output during maintenance boot:\n" + w[-1800:])
        return w

    def run_cmd(self, cmd: str) -> tuple[int, str, str]:
        self.seq += 1
        marker = f"{self.seq:04d}"
        begin_tok = f"__OSPKG_V2_B{marker}__"
        end_tok = f"__OSPKG_V2_E{marker}__"
        line = (
            "printf '__OSPKG_V2_B%s__\\n' '"
            + marker
            + "'; "
            + cmd
            + "; __v2rc=$?; printf '__OSPKG_V2_E%s__%d\\n' '"
            + marker
            + "' \"$__v2rc\"\n"
        )
        self._send_line(line)
        begin_re = re.compile(r"(?:^|\n)" + re.escape(begin_tok) + r"\r?\n")
        end_re = re.compile(r"(?:^|\n)" + re.escape(end_tok) + r"(\d+)\r?\n")
        w = self.sess.wait_for(
            lambda w: FATAL_RE.search(w) or end_re.search(w) is not None
        )
        if not w:
            raise AssertionError(
                f"command timed out: {cmd}\nserial tail:\n" + self.sess.text[-2500:]
            )
        if FATAL_RE.search(w):
            raise AssertionError(f"fatal serial output during command {cmd!r}:\n" + w[-1800:])
        em = end_re.search(w)
        # A silent command makes the guest print the begin marker line
        # immediately followed by the end marker line; the two anchored
        # regexes then share the separating newline (begin consumes it as
        # its tail, end matches it as its line-start anchor), so begin must
        # be searched on the whole window with only its position checked
        # against the end match -- an endpos-limited search would cut the
        # begin match short and never find it.
        bm = begin_re.search(w) if em else None
        if not em or not bm or bm.start() >= em.start():
            raise AssertionError(
                f"missing command markers for {cmd!r}:\n" + w[-1800:]
            )
        out = w[bm.end():em.start()].replace("\r", "").strip("\n")
        rc = int(em.group(1))
        return rc, out, w

    def shutdown(self) -> None:
        self._send_line("/bin/poweroff\n")
        w = self.sess.wait_for(
            lambda w: "init: calling reboot" in w or FATAL_RE.search(w)
        )
        if not w:
            pass
        full = self.sess.text
        if FATAL_RE.search(full):
            raise AssertionError("fatal serial output during shutdown:\n" + full[-1800:])
        if "init: calling reboot" not in full:
            raise AssertionError(
                "missing init shutdown evidence; serial tail:\n" + full[-2500:]
            )
        self.sess.stop()


def assert_sentinel(entry: dict[str, str], **expected: str) -> None:
    for key, value in expected.items():
        if value is None:
            continue
        got = entry.get(key)
        if got != value:
            raise AssertionError(
                f"sentinel {key}={got!r}, expected {value!r}; entry={entry}"
            )
    if not entry.get("boot_id") or entry["boot_id"] == "unknown":
        raise AssertionError(f"sentinel missing boot_id: {entry}")


def require_sentinel_line(serial_text: str, index: int) -> dict[str, str]:
    entries = parse_sentinel_text(serial_text)
    if len(entries) <= index:
        raise AssertionError(
            f"expected at least {index + 1} sentinel lines, got {len(entries)}; "
            "serial tail:\n" + serial_text[-2000:]
        )
    return entries[index]


def assert_recovery_before_sentinel(serial_text: str, label: str) -> None:
    rec = serial_text.find(RECOVERY_MARKER)
    sen = serial_text.find("OSPKG-V2-SENTINEL")
    if rec < 0:
        raise AssertionError(
            f"{label}: missing automatic recovery log {RECOVERY_MARKER!r}; "
            "serial tail:\n" + serial_text[-2500:]
        )
    if sen < 0:
        raise AssertionError(f"{label}: missing sentinel line; serial tail:\n" + serial_text[-2500:])
    if not rec < sen:
        raise AssertionError(
            f"{label}: recovery log did not precede sentinel (rec={rec}, sen={sen})"
        )


def assert_no_recovery(serial_text: str, label: str) -> None:
    if RECOVERY_MARKER in serial_text:
        raise AssertionError(
            f"{label}: unexpected recovery log on clean boot; serial tail:\n"
            + serial_text[-2500:]
        )


class Ctx:
    def __init__(self, args: argparse.Namespace, run_dir: Path, dtb: Path | None) -> None:
        self.args = args
        self.arch = args.arch
        self.run_dir = run_dir
        self.dtb = dtb
        self.preinstalled = Path(args.preinstalled_image)
        self.uninstalled = Path(args.uninstalled_image)
        self.baseline: dict[str, object] = {}
        self.signed: dict | None = None

    def make_guest(
        self, disk: Path, case_dir: Path, label: str, *, network: bool = False
    ) -> Guest:
        boot_dir = case_dir / label
        boot_dir.mkdir(parents=True, exist_ok=True)
        timeout = max(self.args.timeout, 240.0) if network else self.args.timeout
        if self.arch == "aarch64":
            assert self.dtb is not None
            profile = MachineProfile(
                arch="aarch64",
                firmware=self.args.firmware,
                image=str(disk),
                cpus=1,
                memory=512,
                dtb=str(self.dtb),
                snapshot=False,
                writable=True,
                qemu_bin=self.args.qemu,
                serial_stdin=True,
                extra_qemu_args=list(AARCH64_EXTRA),
            )
        else:
            profile = MachineProfile(
                arch="x86_64",
                firmware=self.args.firmware,
                image=str(disk),
                cpus=1,
                memory=512,
                snapshot=False,
                qemu_bin=self.args.qemu,
                serial_stdin=True,
                extra_qemu_args=list(X86_NET_EXTRA if network else ()),
            )
        return Guest(profile, boot_dir, timeout, self.arch)

    def new_case(self, name: str, source: Path) -> tuple[Path, Path]:
        case_dir = self.run_dir / name
        case_dir.mkdir(parents=True, exist_ok=True)
        disk = case_dir / "disk.img"
        clone_disk(source, disk)
        return case_dir, disk

    def poweroff_and_fsck(self, guest: Guest, disk: Path, label: str) -> None:
        guest.shutdown()
        ok, out = check_ext2_fsck(disk)
        if not ok:
            raise AssertionError(f"{label}: ext2 fsck failed after shutdown:\n{out}")

    def check_preinstalled_baseline_view(self, view: DiskView, label: str) -> None:
        payload = view.read("/bin/sqlite3")
        if payload is None:
            raise AssertionError(f"{label}: baseline preinstalled image lacks /bin/sqlite3")
        if payload != self.baseline["payload"]:
            raise AssertionError(f"{label}: /bin/sqlite3 differs from baseline payload")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError(f"{label}: installed.db missing sqlite3 entry")
        files = view.read(FILES_SQLITE_PATH)
        if files is None:
            raise AssertionError(f"{label}: missing files/sqlite3.list")
        if "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError(f"{label}: files/sqlite3.list missing /bin/sqlite3")


def check_online_sqlite(ctx: Ctx, guest: Guest, label: str) -> None:
    rc, out, _ = guest.run_cmd("/bin/sqlite3 --version")
    if rc != 0 or SQLITE3_VERSION not in out:
        raise AssertionError(f"{label}: sqlite3 --version rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd(
        "rm -f /sqlite-v2-check.db; printf '.mode list\\nCREATE TABLE t(x); INSERT INTO t VALUES(42); SELECT x FROM t;' "
        "| /bin/sqlite3 /sqlite-v2-check.db"
    )
    if rc != 0 or not re.search(r"(?m)^42\s*$", out):
        raise AssertionError(f"{label}: sqlite3 query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " owner /bin/sqlite3")
    if rc != 0 or "/bin/sqlite3\tsqlite3\t" not in out:
        raise AssertionError(f"{label}: owner query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " files sqlite3")
    if rc != 0 or "/bin/sqlite3" not in out:
        raise AssertionError(f"{label}: files query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " verify")
    if rc != 0:
        raise AssertionError(f"{label}: verify failed rc={rc} out={out!r}")


def case_functional_preinstalled(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("functional_preinstalled", ctx.preinstalled)
    with disk_view(disk, case_dir, "pre0") as view:
        ctx.check_preinstalled_baseline_view(view, "functional_preinstalled/pre")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        first = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            first, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )

        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " list")
        if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[installed\]", out):
            raise AssertionError(f"list (preinstalled): rc={rc} out={out!r}")

        check_online_sqlite(ctx, g, "functional_preinstalled/installed")

        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " remove sqlite3")
        if rc != 0:
            raise AssertionError(f"remove sqlite3 rc={rc} out={out!r}")
        rc, _, _ = g.run_cmd("test ! -e /bin/sqlite3")
        if rc != 0:
            raise AssertionError("remove sqlite3 did not delete /bin/sqlite3")
        rc, _, _ = g.run_cmd("test ! -e " + FILES_SQLITE_PATH)
        if rc != 0:
            raise AssertionError("remove sqlite3 did not delete files/sqlite3.list")
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " verify")
        if rc != 0:
            raise AssertionError(f"verify after remove rc={rc} out={out!r}")

        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " install sqlite3")
        if rc != 0:
            raise AssertionError(f"reinstall sqlite3 rc={rc} out={out!r}")
        check_online_sqlite(ctx, g, "functional_preinstalled/reinstalled")

        ctx.poweroff_and_fsck(g, disk, "functional_preinstalled")

    with disk_view(disk, case_dir, "post0") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("functional_preinstalled: txn.log unexpectedly present")
        ctx.check_preinstalled_baseline_view(view, "functional_preinstalled/post")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(f"functional_preinstalled: expected 1 sentinel line, got {entries}")
        assert_sentinel(
            entries[-1], txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )


def case_functional_uninstalled(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("functional_uninstalled", ctx.uninstalled)
    sample_paths = (
        "/bin/gui_catalog_probe",
        "/usr/share/applications/sample.app",
        "/usr/share/applications/icons/sample.argb",
    )
    with disk_view(disk, case_dir, "pre0") as view:
        if view.exists("/bin/sqlite3"):
            raise AssertionError("functional_uninstalled: /bin/sqlite3 already present")
        if db_entry_line(view, "sqlite3") is not None:
            raise AssertionError("functional_uninstalled: sqlite3 already in installed.db")
        if view.exists(FILES_SQLITE_PATH):
            raise AssertionError("functional_uninstalled: files/sqlite3.list already present")
        for path in sample_paths:
            if view.exists(path):
                raise AssertionError(f"functional_uninstalled: {path} already present")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        first = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            first, txn="absent", sqlite3="absent", db_sqlite="absent",
            files_sqlite="absent", reboot_pending="absent",
        )
        rc, _, _ = g.run_cmd("test ! -e /bin/sqlite3")
        if rc != 0:
            raise AssertionError("functional_uninstalled: /bin/sqlite3 present at boot")
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " list")
        if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[available\]", out):
            raise AssertionError(f"list (uninstalled): rc={rc} out={out!r}")
        if not re.search(r"(?m)^gui-catalog-sample\s+.*\[available\]", out):
            raise AssertionError(f"list (uninstalled): gui-catalog-sample missing: {out!r}")

        # GUI catalog sample package install / owner / remove checks.
        rc, _, _ = g.run_cmd(
            "test ! -e /bin/gui_catalog_probe && "
            "test ! -e /usr/share/applications/sample.app && "
            "test ! -e /usr/share/applications/icons/sample.argb"
        )
        if rc != 0:
            raise AssertionError("functional_uninstalled: sample GUI app files present before install")
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " install gui-catalog-sample")
        if rc != 0:
            raise AssertionError(f"install gui-catalog-sample rc={rc} out={out!r}")
        for path in sample_paths:
            rc, _, _ = g.run_cmd("test -f " + path)
            if rc != 0:
                raise AssertionError(f"functional_uninstalled: missing installed {path}")
            rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " owner " + path)
            if rc != 0 or (path + "\tgui-catalog-sample\t") not in out:
                raise AssertionError(
                    f"owner query for {path} failed rc={rc} out={out!r}"
                )
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " verify")
        if rc != 0:
            raise AssertionError(f"verify after sample install rc={rc} out={out!r}")
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " remove gui-catalog-sample")
        if rc != 0:
            raise AssertionError(f"remove gui-catalog-sample rc={rc} out={out!r}")
        for path in sample_paths:
            rc, _, _ = g.run_cmd("test ! -e " + path)
            if rc != 0:
                raise AssertionError(f"functional_uninstalled: {path} still present after remove")
        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " verify")
        if rc != 0:
            raise AssertionError(f"verify after sample remove rc={rc} out={out!r}")

        rc, out, _ = g.run_cmd("ospkg -q --local-repo " + LOCAL_REPO + " install sqlite3")
        if rc != 0:
            raise AssertionError(f"install sqlite3 rc={rc} out={out!r}")
        check_online_sqlite(ctx, g, "functional_uninstalled/installed")
        ctx.poweroff_and_fsck(g, disk, "functional_uninstalled/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("functional_uninstalled: txn.log present after install")
        payload = view.read("/bin/sqlite3")
        if payload is None or payload != ctx.baseline["payload"]:
            raise AssertionError("functional_uninstalled: installed payload differs from baseline")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError("functional_uninstalled: installed.db missing sqlite3")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("functional_uninstalled: files list missing /bin/sqlite3")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(f"functional_uninstalled: expected 1 sentinel line, got {entries}")
        assert_sentinel(
            entries[0], txn="absent", sqlite3="absent", db_sqlite="absent",
            files_sqlite="absent", reboot_pending="absent",
        )

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_boot()
        assert_no_recovery(g.sess.text, "functional_uninstalled/boot2")
        second = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            second, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        ctx.poweroff_and_fsck(g, disk, "functional_uninstalled/boot2")

    with disk_view(disk, case_dir, "post1") as view:
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 2:
            raise AssertionError(f"functional_uninstalled: expected 2 sentinel lines, got {entries}")
        assert_sentinel(
            entries[-1], txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        payload = view.read("/bin/sqlite3")
        if payload is None or payload != ctx.baseline["payload"]:
            raise AssertionError("functional_uninstalled: payload changed after cold boot")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError("functional_uninstalled: installed.db lost sqlite3")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("functional_uninstalled: files list lost /bin/sqlite3")


def case_backup_post_swap(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("backup_post_swap", ctx.preinstalled)
    with disk_view(disk, case_dir, "pre0") as view:
        ctx.check_preinstalled_baseline_view(view, "backup_post_swap/pre")
        baseline_db_line = db_entry_line(view, "sqlite3")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        first = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(first, txn="absent", sqlite3="present")
        rc, out, _ = g.run_cmd(
            "OSPKG_TEST_FAIL_AT=BACKUP_POST_SWAP ospkg -q --local-repo "
            + LOCAL_REPO + " remove sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"BACKUP_POST_SWAP failpoint rc={rc}, expected 99; out={out!r}")
        ctx.poweroff_and_fsck(g, disk, "backup_post_swap/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None:
            raise AssertionError("backup_post_swap: txn.log missing after failpoint")
        if txn.get("state") != "BACKUP" or txn.get("op") != "remove" or txn.get("name") != "sqlite3":
            raise AssertionError(f"backup_post_swap: unexpected txn states: {txn}")
        payload = view.read("/bin/sqlite3")
        if payload != ctx.baseline["payload"]:
            raise AssertionError("backup_post_swap: payload changed before commit")
        if db_entry_line(view, "sqlite3") != baseline_db_line:
            raise AssertionError("backup_post_swap: installed.db sqlite3 entry changed")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("backup_post_swap: files list lost /bin/sqlite3")
        backup = view.read(BACKUP_SQLITE_PATH)
        if backup != ctx.baseline["payload"]:
            raise AssertionError("backup_post_swap: backup payload differs from baseline")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1 or entries[0]["txn"] != "absent":
            raise AssertionError(f"backup_post_swap: unexpected sentinel log {entries}")

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_boot()
        assert_recovery_before_sentinel(g.sess.text, "backup_post_swap/boot2")
        second = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            second, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        ctx.poweroff_and_fsck(g, disk, "backup_post_swap/boot2")

    with disk_view(disk, case_dir, "post1") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("backup_post_swap: txn.log still present after recovery")
        ctx.check_preinstalled_baseline_view(view, "backup_post_swap/recovered")
        if view.exists(BACKUP_SQLITE_PATH):
            raise AssertionError("backup_post_swap: backup snapshot not cleaned")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 2:
            raise AssertionError(f"backup_post_swap: expected 2 sentinel lines, got {entries}")
        assert_sentinel(entries[-1], txn="absent", sqlite3="present")

    with ctx.make_guest(disk, case_dir, "boot3") as g:
        g.wait_boot()
        assert_no_recovery(g.sess.text, "backup_post_swap/boot3")
        third = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(third, txn="absent", sqlite3="present")
        ctx.poweroff_and_fsck(g, disk, "backup_post_swap/boot3")

    with disk_view(disk, case_dir, "post2") as view:
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 3:
            raise AssertionError(f"backup_post_swap: expected 3 sentinel lines, got {entries}")
        assert_sentinel(entries[-1], txn="absent", sqlite3="present")


def case_commit_mid(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("commit_mid", ctx.preinstalled)
    with disk_view(disk, case_dir, "pre0") as view:
        ctx.check_preinstalled_baseline_view(view, "commit_mid/pre")
        baseline_db_line = db_entry_line(view, "sqlite3")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        rc, out, _ = g.run_cmd(
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg -q --local-repo "
            + LOCAL_REPO + " remove sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"COMMIT_MID failpoint rc={rc}, expected 99; out={out!r}")
        ctx.poweroff_and_fsck(g, disk, "commit_mid/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "COMMIT" or txn.get("name") != "sqlite3":
            raise AssertionError(f"commit_mid: unexpected txn: {txn}")
        if view.exists("/bin/sqlite3"):
            raise AssertionError("commit_mid: payload should be removed at COMMIT_MID")
        if db_entry_line(view, "sqlite3") != baseline_db_line:
            raise AssertionError("commit_mid: installed.db changed before COMMIT_MID")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("commit_mid: files list changed before COMMIT_MID")
        if view.read(BACKUP_SQLITE_PATH) != ctx.baseline["payload"]:
            raise AssertionError("commit_mid: backup payload differs from baseline")

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_boot()
        assert_recovery_before_sentinel(g.sess.text, "commit_mid/boot2")
        second = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            second, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        ctx.poweroff_and_fsck(g, disk, "commit_mid/boot2")

    with disk_view(disk, case_dir, "post1") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("commit_mid: txn.log still present after recovery")
        ctx.check_preinstalled_baseline_view(view, "commit_mid/recovered")
        if view.exists(BACKUP_SQLITE_PATH):
            raise AssertionError("commit_mid: backup snapshot not cleaned")

    with ctx.make_guest(disk, case_dir, "boot3") as g:
        g.wait_boot()
        assert_no_recovery(g.sess.text, "commit_mid/boot3")
        third = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(third, txn="absent", sqlite3="present")
        ctx.poweroff_and_fsck(g, disk, "commit_mid/boot3")

    with disk_view(disk, case_dir, "post2") as view:
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 3:
            raise AssertionError(f"commit_mid: expected 3 sentinel lines, got {entries}")
        assert_sentinel(entries[-1], txn="absent", sqlite3="present")


def case_db_published(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("db_published", ctx.uninstalled)

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        first = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(first, txn="absent", sqlite3="absent", db_sqlite="absent")
        rc, out, _ = g.run_cmd(
            "OSPKG_TEST_FAIL_AT=DB_PUBLISHED ospkg -q --local-repo "
            + LOCAL_REPO + " install sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"DB_PUBLISHED failpoint rc={rc}, expected 99; out={out!r}")
        ctx.poweroff_and_fsck(g, disk, "db_published/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "COMMIT" or txn.get("op") != "install":
            raise AssertionError(f"db_published: unexpected txn: {txn}")
        if txn.get("name") != "sqlite3":
            raise AssertionError(f"db_published: unexpected txn name: {txn}")
        payload = view.read("/bin/sqlite3")
        if payload is None or payload != ctx.baseline["payload"]:
            raise AssertionError("db_published: published payload missing or differs from baseline")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError("db_published: installed.db lacks published sqlite3 entry")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("db_published: published files list missing /bin/sqlite3")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1 or entries[0]["sqlite3"] != "absent":
            raise AssertionError(f"db_published: unexpected sentinel log {entries}")

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_boot()
        assert_recovery_before_sentinel(g.sess.text, "db_published/boot2")
        second = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            second, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        ctx.poweroff_and_fsck(g, disk, "db_published/boot2")

    with disk_view(disk, case_dir, "post1") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("db_published: txn.log still present after recovery")
        payload = view.read("/bin/sqlite3")
        if payload is None or payload != ctx.baseline["payload"]:
            raise AssertionError("db_published: payload lost after finish-commit recovery")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError("db_published: installed.db lost sqlite3 after recovery")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("db_published: files list lost /bin/sqlite3 after recovery")

    with ctx.make_guest(disk, case_dir, "boot3") as g:
        g.wait_boot()
        assert_no_recovery(g.sess.text, "db_published/boot3")
        third = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(third, txn="absent", sqlite3="present", db_sqlite="present")
        ctx.poweroff_and_fsck(g, disk, "db_published/boot3")

    with disk_view(disk, case_dir, "post2") as view:
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 3:
            raise AssertionError(f"db_published: expected 3 sentinel lines, got {entries}")
        assert_sentinel(entries[-1], txn="absent", sqlite3="present")


def case_rollback_mid(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("rollback_mid", ctx.preinstalled)
    with disk_view(disk, case_dir, "pre0") as view:
        ctx.check_preinstalled_baseline_view(view, "rollback_mid/pre")
        baseline_db_line = db_entry_line(view, "sqlite3")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        rc, out, _ = g.run_cmd(
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg -q --local-repo "
            + LOCAL_REPO + " remove sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"rollback_mid COMMIT_MID rc={rc}, expected 99; out={out!r}")
        rc, out, _ = g.run_cmd("OSPKG_TEST_FAIL_AT=ROLLBACK_MID ospkg -q recover")
        if rc != 99:
            raise AssertionError(f"rollback_mid ROLLBACK_MID rc={rc}, expected 99; out={out!r}")
        ctx.poweroff_and_fsck(g, disk, "rollback_mid/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "ROLLBACK_APPLY":
            raise AssertionError(f"rollback_mid: unexpected txn: {txn}")
        if txn.get("name") != "sqlite3":
            raise AssertionError(f"rollback_mid: unexpected txn name: {txn}")
        if view.exists("/bin/sqlite3"):
            raise AssertionError("rollback_mid: payload should still be missing")
        if db_entry_line(view, "sqlite3") != baseline_db_line:
            raise AssertionError("rollback_mid: installed.db should still be old generation")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("rollback_mid: files list should still be old generation")
        if view.read(BACKUP_SQLITE_PATH) != ctx.baseline["payload"]:
            raise AssertionError("rollback_mid: backup evidence differs from baseline")

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_boot()
        assert_recovery_before_sentinel(g.sess.text, "rollback_mid/boot2")
        second = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(
            second, txn="absent", sqlite3="present", db_sqlite="present",
            files_sqlite="present", reboot_pending="absent",
        )
        ctx.poweroff_and_fsck(g, disk, "rollback_mid/boot2")

    with disk_view(disk, case_dir, "post1") as view:
        if view.exists(TXN_PATH):
            raise AssertionError("rollback_mid: txn.log still present after recovery")
        ctx.check_preinstalled_baseline_view(view, "rollback_mid/recovered")
        if view.exists(BACKUP_SQLITE_PATH):
            raise AssertionError("rollback_mid: backup snapshot not cleaned")

    with ctx.make_guest(disk, case_dir, "boot3") as g:
        g.wait_boot()
        assert_no_recovery(g.sess.text, "rollback_mid/boot3")
        third = require_sentinel_line(g.sess.text, 0)
        assert_sentinel(third, txn="absent", sqlite3="present")
        ctx.poweroff_and_fsck(g, disk, "rollback_mid/boot3")

    with disk_view(disk, case_dir, "post2") as view:
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 3:
            raise AssertionError(f"rollback_mid: expected 3 sentinel lines, got {entries}")
        assert_sentinel(entries[-1], txn="absent", sqlite3="present")


def case_corrupted_backup(ctx: Ctx) -> None:
    case_dir, disk = ctx.new_case("corrupted_backup", ctx.preinstalled)
    with disk_view(disk, case_dir, "pre0") as view:
        ctx.check_preinstalled_baseline_view(view, "corrupted_backup/pre")
        baseline_db_line = db_entry_line(view, "sqlite3")

    with ctx.make_guest(disk, case_dir, "boot1") as g:
        g.wait_boot()
        rc, out, _ = g.run_cmd(
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg -q --local-repo "
            + LOCAL_REPO + " remove sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"corrupted_backup COMMIT_MID rc={rc}, expected 99; out={out!r}")
        ctx.poweroff_and_fsck(g, disk, "corrupted_backup/boot1")

    with disk_view(disk, case_dir, "post0") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "COMMIT":
            raise AssertionError(f"corrupted_backup: unexpected txn before corruption: {txn}")
        if view.exists("/bin/sqlite3"):
            raise AssertionError("corrupted_backup: payload should be missing before corruption")
        if db_entry_line(view, "sqlite3") != baseline_db_line:
            raise AssertionError("corrupted_backup: installed.db changed before corruption")
        backup = view.read(BACKUP_SQLITE_PATH)
        if backup != ctx.baseline["payload"]:
            raise AssertionError("corrupted_backup: backup does not match baseline before corruption")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(f"corrupted_backup: expected 1 sentinel line, got {entries}")
        view.write(BACKUP_SQLITE_PATH, CORRUPT_BYTES)

    with disk_view(disk, case_dir, "post0verify") as view:
        if view.read(BACKUP_SQLITE_PATH) != CORRUPT_BYTES:
            raise AssertionError("corrupted_backup: corruption did not persist to disk image")
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "COMMIT":
            raise AssertionError(f"corrupted_backup: txn changed by corruption edit: {txn}")

    with ctx.make_guest(disk, case_dir, "boot2") as g:
        g.wait_maintenance()
        full = g.sess.text
        if "OSPKG-V2-SENTINEL" in full:
            raise AssertionError(
                "corrupted_backup: sentinel/optional service ran despite corrupt backup"
            )
        if "init: phase SYSINIT" in full:
            raise AssertionError(
                "corrupted_backup: SYSINIT phase ran despite corrupt backup"
            )
        if "init: ospkg recover failed" not in full:
            raise AssertionError(
                "corrupted_backup: missing init recover failure log; tail:\n" + full[-2500:]
            )
        if "ospkg:" not in full:
            raise AssertionError(
                "corrupted_backup: missing ospkg diagnostic; tail:\n" + full[-2500:]
            )
        rc, out, _ = g.run_cmd("/bin/busybox echo MAINT_BUSYBOX_OK")
        if rc != 0 or "MAINT_BUSYBOX_OK" not in out:
            raise AssertionError(
                f"corrupted_backup: maintenance busybox command failed rc={rc} out={out!r}"
            )
        g.shutdown()
        ok, fsck_out = check_ext2_fsck(disk)
        if not ok:
            raise AssertionError(f"corrupted_backup: fsck failed after maintenance shutdown:\n{fsck_out}")

    with disk_view(disk, case_dir, "post1") as view:
        txn = parse_txn_text(view.read_text(TXN_PATH))
        if txn is None or txn.get("state") != "COMMIT" or txn.get("op") != "remove":
            raise AssertionError(f"corrupted_backup: txn evidence not preserved: {txn}")
        if txn.get("name") != "sqlite3":
            raise AssertionError(f"corrupted_backup: txn package evidence lost: {txn}")
        if view.read(BACKUP_SQLITE_PATH) != CORRUPT_BYTES:
            raise AssertionError("corrupted_backup: corrupted backup evidence was modified/deleted")
        if db_entry_line(view, "sqlite3") != baseline_db_line:
            raise AssertionError("corrupted_backup: installed.db changed during failed recovery")
        if view.exists("/bin/sqlite3"):
            raise AssertionError("corrupted_backup: payload changed during failed recovery")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("corrupted_backup: files list changed during failed recovery")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(
                f"corrupted_backup: sentinel log changed during maintenance boot: {entries}"
            )


class QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, format, *args):  # noqa: A002
        pass


class RepoServer:
    """Host-side static HTTP server for a signed repository store."""

    def __init__(self, root_dir: Path) -> None:
        self.root_dir = Path(root_dir)
        handler = partial(QuietHandler, directory=str(self.root_dir))
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self._stopped = False

    def start(self) -> None:
        self.thread.start()

    def stop(self) -> None:
        if self._stopped:
            return
        self._stopped = True
        self.httpd.shutdown()
        self.httpd.server_close()
        self.thread.join(timeout=5.0)


def _require_signed(ctx: Ctx) -> dict:
    if not ctx.signed:
        raise RuntimeError("artifact.json is missing signed repository metadata")
    return ctx.signed


def _signed_trust_policy() -> tuple[list[dict], dict]:
    trust = pkg_signing.load_trust(TRUST_TEST_PATH)
    policy = json.loads(RELEASE_POLICY_PATH.read_text(encoding="utf-8"))
    return trust, policy


def _derive_test_key(key_id: str, channel: str, seed: bytes) -> dict:
    scalar = hashlib.sha256(seed).hexdigest()
    return pkg_signing.private_key_from_scalar(key_id, channel, scalar)


def _channel_current_path(store: Path, info: dict, channel: str) -> Path:
    return (
        store
        / "channels"
        / channel
        / info["arch"]
        / info["platform"]
        / info["abi"]
        / "current"
    )


def _signed_case_store(ctx: Ctx, case_dir: Path) -> Path:
    info = _require_signed(ctx)
    src = Path(info["store"])
    dst = case_dir / "signed-store"
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)
    for channel in ("testing", "stable"):
        evidence = Path(info["initial"][channel])
        dest = _channel_current_path(dst, info, channel)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(evidence, dest)
    return dst


def _host_verify(store: Path, info: dict, channel: str, trust: list[dict], policy: dict) -> dict:
    return pkg_release.verify_channel(
        store, info["profile"], channel, trust, policy
    )


def _assert_host_rejects(fn, label: str) -> None:
    try:
        fn()
    except (pkg_release.ReleaseError, pkg_signing.SigningError):
        return
    raise AssertionError(f"{label}: host unexpectedly accepted invalid release input")


def _write_repo_conf(
    disk: Path, case_dir: Path, tag: str, port: int, channel: str
) -> bytes:
    conf = f"url=http://10.0.2.2:{port}\nchannel={channel}\n".encode("utf-8")
    with disk_view(disk, case_dir, tag) as view:
        if not view.exists("/etc/ospkg"):
            raise AssertionError("prepared image is missing /etc/ospkg directory")
        view.write(REPO_CONF_PATH, conf)
    return conf


def parse_signed_state(text: str) -> dict[str, object]:
    lines = text.replace("\r", "").splitlines()
    if len(lines) != 10 or lines[0] != "ospkg-signed-state-v2":
        raise AssertionError(f"invalid signed state file: {text!r}")
    if lines[1] != "format=2":
        raise AssertionError(f"signed state missing format=2: {lines[1]!r}")
    fields: dict[str, str] = {}
    for index, key in enumerate(
        ("channel", "arch", "platform", "abi", "sequence", "snapshot",
         "release_sha256", "index_sha256"),
        start=2,
    ):
        prefix = key + "="
        if not lines[index].startswith(prefix):
            raise AssertionError(
                f"signed state line {index} expected {prefix!r}, got {lines[index]!r}"
            )
        fields[key] = lines[index][len(prefix):]
    if not fields["sequence"].isdigit() or int(fields["sequence"]) <= 0:
        raise AssertionError(f"signed state invalid sequence: {fields['sequence']!r}")
    fields["sequence"] = int(fields["sequence"])
    return fields


def _cache_paths(info: dict, channel: str, sequence: int, snapshot: str) -> tuple[str, str]:
    base = "/var/lib/pkg/cache"
    state = (
        f"{base}/signed-{channel}-{info['arch']}-{info['platform']}-"
        f"{info['abi']}.state"
    )
    gen = (
        f"{base}/signed-gen-{channel}-{info['arch']}-{info['platform']}-"
        f"{info['abi']}-{sequence}-{snapshot}"
    )
    return state, gen


def _read_guest_file(guest: Guest, path: str) -> str:
    rc, out, _ = guest.run_cmd(f"/bin/cat {path}")
    if rc != 0:
        raise AssertionError(f"guest cat {path} failed rc={rc} out={out!r}")
    lines = out.replace("\r", "").splitlines()
    while lines and (lines[0].startswith("[LDSO-") or lines[0] == "OS01_LDSO"):
        lines.pop(0)
    return "\n".join(lines)


def _guest_sha256(guest: Guest, path: str) -> str:
    rc, out, _ = guest.run_cmd(f"/bin/busybox sha256sum {path}")
    if rc != 0:
        raise AssertionError(f"guest sha256sum {path} failed rc={rc} out={out!r}")
    match = re.search(r"(?m)^([0-9a-f]{64})\s+\S", out)
    if not match:
        raise AssertionError(f"guest sha256sum {path}: malformed output {out!r}")
    return match.group(1)


def _capture_cache_hashes(guest: Guest, state_path: str, gen_dir: str) -> dict[str, str]:
    result = {"state": _guest_sha256(guest, state_path)}
    for name in ("current", "release.json", "release.sig", "INDEX.v2"):
        result[name] = _guest_sha256(guest, f"{gen_dir}/{name}")
    return result


def _assert_cache_unchanged(
    guest: Guest,
    state_path: str,
    gen_dir: str,
    before: dict[str, str],
    label: str,
) -> None:
    after = _capture_cache_hashes(guest, state_path, gen_dir)
    if after != before:
        raise AssertionError(
            f"{label}: signed cache changed after rejected update: before={before} after={after}"
        )


def _assert_guest_current(
    guest: Guest,
    url: str,
    dest: str,
    expected_bytes: bytes,
    channel: str,
    sequence: int,
    snapshot: str,
    release_sha: str,
    label: str,
) -> None:
    expected_sha = hashlib.sha256(expected_bytes).hexdigest()
    cmd = (
        f"i=0; while ! /bin/curl --connect-timeout 5 -fsSL -o {dest} {url}; do "
        "i=$((i+1)); [ $i -ge 20 ] && break; sleep 1; done; "
        f"/bin/busybox sha256sum {dest}"
    )
    rc, out, _ = guest.run_cmd(cmd)
    if rc != 0 or expected_sha not in out:
        raise AssertionError(
            f"{label}: guest wget {url} failed rc={rc} out={out!r} expected={expected_sha}"
        )
    rc, body, _ = guest.run_cmd(f"/bin/cat {dest}")
    if rc != 0:
        raise AssertionError(f"{label}: guest cat {dest} failed rc={rc} out={body!r}")
    lines = body.replace("\r", "").splitlines()
    required = [
        "ospkg-current-v2",
        "format=2",
        f"channel={channel}",
        f"arch={guest.arch}",
        f"sequence={sequence}",
        f"snapshot={snapshot}",
        f"release_sha256={release_sha}",
    ]
    for line in required:
        if line not in lines:
            raise AssertionError(
                f"{label}: current pointer missing {line!r}; lines={lines}"
            )


def check_signed_sqlite(guest: Guest, label: str) -> None:
    rc, out, _ = guest.run_cmd("/bin/sqlite3 --version")
    if rc != 0 or SQLITE3_VERSION not in out:
        raise AssertionError(f"{label}: sqlite3 --version rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd(
        "rm -f /sqlite-v2-check.db; printf '.mode list\\nCREATE TABLE t(x); INSERT INTO t VALUES(42); SELECT x FROM t;' "
        "| /bin/sqlite3 /sqlite-v2-check.db"
    )
    if rc != 0 or not re.search(r"(?m)^42\s*$", out):
        raise AssertionError(f"{label}: sqlite3 query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q owner /bin/sqlite3")
    if rc != 0 or "/bin/sqlite3\tsqlite3\t" not in out:
        raise AssertionError(f"{label}: owner query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q files sqlite3")
    if rc != 0 or "/bin/sqlite3" not in out:
        raise AssertionError(f"{label}: files query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q verify")
    # The signed-channel cases rewrite /etc/ospkg/repo.conf before boot to
    # point at the local HTTP snapshot.  base-files owns that path as a
    # config baseline, so verify is expected to report exactly this
    # modified-config entry (and no other deviation).
    allowed_config = {"modified-config\tbase-files\t/etc/ospkg/repo.conf"}
    verify_lines = {line.strip() for line in out.splitlines() if line.strip()}
    if rc == 0:
        if verify_lines:
            raise AssertionError(f"{label}: verify reported lines rc=0 out={out!r}")
    elif verify_lines != allowed_config:
        raise AssertionError(f"{label}: verify failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg -q list")
    if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[installed\]", out):
        raise AssertionError(f"{label}: list (installed) rc={rc} out={out!r}")


def _signed_state_bytes(
    info: dict,
    channel: str,
    sequence: int,
    snapshot: str,
    release_sha: str,
    index_sha: str,
) -> bytes:
    return (
        "ospkg-signed-state-v2\n"
        "format=2\n"
        f"channel={channel}\n"
        f"arch={info['arch']}\n"
        f"platform={info['platform']}\n"
        f"abi={info['abi']}\n"
        f"sequence={sequence}\n"
        f"snapshot={snapshot}\n"
        f"release_sha256={release_sha}\n"
        f"index_sha256={index_sha}\n"
    ).encode("utf-8")


def _forged_stable_current(info: dict, testing_key: dict) -> bytes:
    payload = {
        "format": 2,
        "channel": "stable",
        "arch": info["arch"],
        "platform": info["platform"],
        "abi": info["abi"],
        "sequence": 1,
        "snapshot": info["snapshot_a"],
        "release_sha256": info["release_sha_a"],
    }
    return pkg_signing.make_channel_current(payload, testing_key)


def case_signed_channel_update_install(ctx: Ctx) -> None:
    info = _require_signed(ctx)
    case_dir, disk = ctx.new_case("signed_channel_update_install", ctx.uninstalled)
    store = _signed_case_store(ctx, case_dir)
    trust, policy = _signed_trust_policy()
    arch = info["arch"]
    platform = info["platform"]
    abi = info["abi"]
    profile = info["profile"]
    snap_a = info["snapshot_a"]
    snap_b = info["snapshot_b"]
    release_sha_a = info["release_sha_a"]
    testing_key = _derive_test_key("testing-1", "testing", b"os01-testing-v1")
    stable_key = _derive_test_key("stable-1", "stable", b"os01-stable-v1")

    testing_initial = Path(info["initial"]["testing"]).read_bytes()
    stable_initial = Path(info["initial"]["stable"]).read_bytes()
    testing_a = Path(info["snapshot_a_evidence"]["testing"]).read_bytes()
    stable_a = Path(info["snapshot_a_evidence"]["stable"]).read_bytes()
    if testing_a == stable_a:
        raise AssertionError("testing and stable channel pointers must be signed differently")

    testing_a_verified = pkg_signing.verify_channel_current(testing_a, trust, "testing")
    stable_a_verified = pkg_signing.verify_channel_current(stable_a, trust, "stable")
    for verified, key_id, channel in (
        (testing_a_verified, "testing-1", "testing"),
        (stable_a_verified, "stable-1", "stable"),
    ):
        payload = verified["payload"]
        if (
            payload["channel"] != channel
            or payload["snapshot"] != snap_a
            or payload["sequence"] != 1
            or payload["release_sha256"] != release_sha_a
            or verified["key_id"] != key_id
        ):
            raise AssertionError(
                f"unexpected snapshot-a channel evidence for {channel}: {verified}"
            )
    if (
        testing_a_verified["payload"]["release_sha256"]
        != stable_a_verified["payload"]["release_sha256"]
    ):
        raise AssertionError("testing and stable promotion release_sha256 differ")

    testing_initial_verified = pkg_signing.verify_channel_current(
        testing_initial, trust, "testing"
    )
    stable_initial_verified = pkg_signing.verify_channel_current(
        stable_initial, trust, "stable"
    )
    if (
        testing_initial_verified["payload"]["snapshot"] != snap_b
        or testing_initial_verified["payload"]["sequence"] != 2
    ):
        raise AssertionError(
            f"unexpected testing initial pointer: {testing_initial_verified['payload']}"
        )
    if (
        stable_initial_verified["payload"]["snapshot"] != snap_a
        or stable_initial_verified["payload"]["sequence"] != 1
    ):
        raise AssertionError(
            f"unexpected stable initial pointer: {stable_initial_verified['payload']}"
        )

    stable_v = _host_verify(store, info, "stable", trust, policy)
    testing_v = _host_verify(store, info, "testing", trust, policy)
    if (
        stable_v["snapshot"] != snap_a
        or stable_v["current"]["sequence"] != 1
        or stable_v["current_key_id"] != "stable-1"
        or stable_v["release_sha256"] != release_sha_a
    ):
        raise AssertionError(f"unexpected stable channel verification: {stable_v}")
    if (
        testing_v["snapshot"] != snap_b
        or testing_v["current"]["sequence"] != 2
        or testing_v["current_key_id"] != "testing-1"
    ):
        raise AssertionError(f"unexpected testing channel verification: {testing_v}")

    lock_copy = case_dir / "lock.json"
    shutil.copyfile(info["lock"], lock_copy)
    old_lock_bytes = lock_copy.read_bytes()
    _assert_host_rejects(
        lambda: pkg_release.update_lock(
            store, lock_copy, snap_b, "stable", None, trust, policy
        ),
        "update_lock stable to unpromoted testing snapshot",
    )
    if lock_copy.read_bytes() != old_lock_bytes:
        raise AssertionError("failed stable lock update modified lock bytes")

    stable_path = _channel_current_path(store, info, "stable")
    stable_before_fail = stable_path.read_bytes()
    _assert_host_rejects(
        lambda: pkg_release.promote(
            store, snap_b, 2, "stable", testing_key, trust, policy
        ),
        "promote stable with unauthorized testing key",
    )
    if stable_path.read_bytes() != stable_before_fail:
        raise AssertionError("failed stable promotion advanced stable pointer")

    pkg_release.update_lock(
        store, lock_copy, snap_a, "stable", None, trust, policy
    )
    updated_lock = json.loads(lock_copy.read_text(encoding="utf-8"))
    lock_entry = updated_lock["targets"][profile]
    if (
        lock_entry.get("channel") != "stable"
        or lock_entry.get("channel_sequence") != 1
        or lock_entry.get("snapshot") != snap_a
        or lock_entry.get("release_sha256") != release_sha_a
        or lock_entry.get("index_sha256") != stable_v["index_sha256"]
    ):
        raise AssertionError(f"updated lock entry is unexpected: {lock_entry}")

    server = RepoServer(store)
    server.start()
    port = server.port
    stopped = False
    try:
        repo_conf = _write_repo_conf(disk, case_dir, "pre0", port, "stable")
        with ctx.make_guest(disk, case_dir, "boot1", network=True) as g:
            g.wait_boot()
            first = require_sentinel_line(g.sess.text, 0)
            assert_sentinel(
                first, txn="absent", sqlite3="absent", db_sqlite="absent",
                files_sqlite="absent", reboot_pending="absent",
            )

            base_url = f"http://10.0.2.2:{port}"
            _assert_guest_current(
                g,
                f"{base_url}/channels/stable/{arch}/{platform}/{abi}/current",
                "/tmp/current",
                stable_initial,
                "stable",
                1,
                snap_a,
                release_sha_a,
                "signed_channel/stable-current",
            )

            rc, out, _ = g.run_cmd("ospkg -q update")
            if (
                rc != 0
                or "updated signed index" not in out
                or f"snapshot {snap_a}" not in out
                or f"({len(info['package_names'])} packages for {arch}" not in out
            ):
                raise AssertionError(
                    f"signed_channel: stable update failed rc={rc} out={out!r}"
                )

            state_path, gen_dir = _cache_paths(info, "stable", 1, snap_a)
            state = parse_signed_state(_read_guest_file(g, state_path))
            if (
                state["channel"] != "stable"
                or state["arch"] != arch
                or state["platform"] != platform
                or state["abi"] != abi
                or state["sequence"] != 1
                or state["snapshot"] != snap_a
                or state["release_sha256"] != release_sha_a
                or state["index_sha256"] != stable_v["index_sha256"]
            ):
                raise AssertionError(f"signed_channel: unexpected state: {state}")

            hashes = _capture_cache_hashes(g, state_path, gen_dir)
            expected_hashes = {
                "state": hashlib.sha256(
                    _signed_state_bytes(
                        info, "stable", 1, snap_a, release_sha_a,
                        stable_v["index_sha256"],
                    )
                ).hexdigest(),
                "current": hashlib.sha256(stable_initial).hexdigest(),
                "release.json": release_sha_a,
                "release.sig": sha256_file(
                    Path(info["store"]) / "snapshots" / snap_a / "release.sig"
                ),
                "INDEX.v2": stable_v["index_sha256"],
            }
            if hashes != expected_hashes:
                raise AssertionError(
                    f"signed_channel: cached generation hashes mismatch: "
                    f"got={hashes} expected={expected_hashes}"
                )

            rc, out, _ = g.run_cmd("ospkg -q list")
            if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[available\]", out):
                raise AssertionError(
                    f"signed_channel: list (available) rc={rc} out={out!r}"
                )

            rc, out, _ = g.run_cmd("ospkg -q install sqlite3")
            if (
                rc != 0
                or "installed sqlite3" not in out
                or info["sqlite3"]["version"] not in out
            ):
                raise AssertionError(
                    f"signed_channel: signed install failed rc={rc} out={out!r}"
                )
            check_signed_sqlite(g, "signed_channel/installed")

            stable_path.write_bytes(testing_initial)
            _assert_host_rejects(
                lambda: _host_verify(store, info, "stable", trust, policy),
                "testing pointer served as stable",
            )
            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 2 or "failed verification" not in out:
                raise AssertionError(
                    f"signed_channel: testing-as-stable update rc={rc} out={out!r}"
                )
            _assert_cache_unchanged(
                g, state_path, gen_dir, hashes, "testing-pointer-as-stable"
            )
            check_signed_sqlite(g, "signed_channel/after-testing-pointer")

            stable_path.write_bytes(_forged_stable_current(info, testing_key))
            _assert_host_rejects(
                lambda: _host_verify(store, info, "stable", trust, policy),
                "stable pointer signed by testing key",
            )
            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 2 or "failed verification" not in out:
                raise AssertionError(
                    f"signed_channel: forged stable update rc={rc} out={out!r}"
                )
            _assert_cache_unchanged(
                g, state_path, gen_dir, hashes, "forged-stable-pointer"
            )
            check_signed_sqlite(g, "signed_channel/after-forged-pointer")

            stable_path.write_bytes(stable_initial)
            promote3 = pkg_release.promote(
                store, snap_a, 3, "stable", stable_key, trust, policy
            )
            if promote3["release_sha256"] != release_sha_a:
                raise AssertionError("sequence-3 rollback rehearsal changed release digest")
            seq3_pointer = stable_path.read_bytes()

            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 0 or f"snapshot {snap_a}" not in out:
                raise AssertionError(
                    f"signed_channel: seq3 update failed rc={rc} out={out!r}"
                )
            state_path3, gen_dir3 = _cache_paths(info, "stable", 3, snap_a)
            state3 = parse_signed_state(_read_guest_file(g, state_path3))
            if (
                state3["sequence"] != 3
                or state3["snapshot"] != snap_a
                or state3["release_sha256"] != release_sha_a
            ):
                raise AssertionError(f"signed_channel: unexpected seq3 state: {state3}")
            hashes3 = _capture_cache_hashes(g, state_path3, gen_dir3)
            check_signed_sqlite(g, "signed_channel/after-seq3")

            stable_path.write_bytes(stable_initial)
            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 2 or "sequence rollback" not in out:
                raise AssertionError(
                    f"signed_channel: rollback pointer update rc={rc} out={out!r}"
                )
            _assert_cache_unchanged(
                g, state_path3, gen_dir3, hashes3, "sequence-rollback"
            )
            check_signed_sqlite(g, "signed_channel/after-seq-rollback")

            stable_path.write_bytes(seq3_pointer)
            rc, out, _ = g.run_cmd("ospkg -q remove sqlite3")
            if rc != 0:
                raise AssertionError(f"signed_channel: remove sqlite3 rc={rc} out={out!r}")
            rc, _, _ = g.run_cmd("test ! -e /bin/sqlite3")
            if rc != 0:
                raise AssertionError("signed_channel: remove did not delete payload")

            cache_path = (
                f"/var/lib/pkg/cache/sqlite3-{info['sqlite3']['version']}.tar.zst"
            )
            obj_url = f"{base_url}/{info['sqlite3']['filename']}"
            rc, out, _ = g.run_cmd(
                f"/bin/curl --connect-timeout 15 -fsSL -o {cache_path} {obj_url} && "
                f"/bin/busybox sha256sum {cache_path}"
            )
            if rc != 0 or info["sqlite3"]["sha256"] not in out:
                raise AssertionError(
                    f"signed_channel: guest wget object prefetch rc={rc} out={out!r}"
                )

            server.stop()
            stopped = True

            rc, out, _ = g.run_cmd("ospkg -q install sqlite3")
            if (
                rc != 0
                or "installed sqlite3" not in out
                or info["sqlite3"]["version"] not in out
            ):
                raise AssertionError(
                    f"signed_channel: offline cached install rc={rc} out={out!r}"
                )
            check_signed_sqlite(g, "signed_channel/offline-installed")
            ctx.poweroff_and_fsck(g, disk, "signed_channel_update_install")
    finally:
        if not stopped:
            server.stop()

    with disk_view(disk, case_dir, "post0") as view:
        conf = view.read_text(REPO_CONF_PATH)
        if conf is None or conf.encode("utf-8") != repo_conf:
            raise AssertionError(f"signed_channel: repo.conf mismatch: {conf!r}")
        state_local = (
            f"/var/lib/pkg/cache/signed-stable-{arch}-{platform}-{abi}.state"
        )
        state = parse_signed_state(view.read_text(state_local) or "")
        if (
            state["channel"] != "stable"
            or state["sequence"] != 3
            or state["snapshot"] != snap_a
            or state["release_sha256"] != release_sha_a
            or state["index_sha256"] != stable_v["index_sha256"]
        ):
            raise AssertionError(f"signed_channel: disk state mismatch: {state}")
        gen_local = (
            f"/var/lib/pkg/cache/signed-gen-stable-{arch}-{platform}-{abi}-3-{snap_a}"
        )
        if not view.exists(gen_local + "/current"):
            raise AssertionError("signed_channel: seq3 generation missing on disk")
        if view.exists(TXN_PATH):
            raise AssertionError("signed_channel: txn.log present after offline install")
        payload = view.read("/bin/sqlite3")
        if payload is None or payload != ctx.baseline["payload"]:
            raise AssertionError("signed_channel: installed payload differs from baseline")
        if db_entry_line(view, "sqlite3") is None:
            raise AssertionError("signed_channel: installed.db missing sqlite3")
        files = view.read(FILES_SQLITE_PATH)
        if files is None or "/bin/sqlite3" not in file_list_paths(files):
            raise AssertionError("signed_channel: files list missing /bin/sqlite3")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(f"signed_channel: expected 1 sentinel line, got {entries}")
        assert_sentinel(entries[0], txn="absent", sqlite3="absent")


def case_signed_testing_rollback(ctx: Ctx) -> None:
    info = _require_signed(ctx)
    case_dir, disk = ctx.new_case("signed_testing_rollback", ctx.preinstalled)
    store = _signed_case_store(ctx, case_dir)
    trust, policy = _signed_trust_policy()
    arch = info["arch"]
    platform = info["platform"]
    abi = info["abi"]
    profile = info["profile"]
    snap_a = info["snapshot_a"]
    snap_b = info["snapshot_b"]
    release_sha_a = info["release_sha_a"]
    testing_key = _derive_test_key("testing-1", "testing", b"os01-testing-v1")

    testing_initial = Path(info["initial"]["testing"]).read_bytes()
    stable_initial = Path(info["initial"]["stable"]).read_bytes()

    stable_v = _host_verify(store, info, "stable", trust, policy)
    testing_v = _host_verify(store, info, "testing", trust, policy)
    if (
        stable_v["snapshot"] != snap_a
        or stable_v["current"]["sequence"] != 1
        or stable_v["current_key_id"] != "stable-1"
    ):
        raise AssertionError(f"testing_rollback: unexpected stable channel: {stable_v}")
    if (
        testing_v["snapshot"] != snap_b
        or testing_v["current"]["sequence"] != 2
        or testing_v["current_key_id"] != "testing-1"
    ):
        raise AssertionError(f"testing_rollback: unexpected testing channel: {testing_v}")

    lock_copy = case_dir / "lock.json"
    shutil.copyfile(info["lock"], lock_copy)
    old_lock_bytes = lock_copy.read_bytes()
    _assert_host_rejects(
        lambda: pkg_release.update_lock(
            store, lock_copy, snap_b, "stable", None, trust, policy
        ),
        "testing_rollback: stable lock update to unpromoted snapshot",
    )
    if lock_copy.read_bytes() != old_lock_bytes:
        raise AssertionError("testing_rollback: failed stable lock update changed lock")

    server = RepoServer(store)
    server.start()
    port = server.port
    stopped = False
    try:
        repo_conf = _write_repo_conf(disk, case_dir, "pre0", port, "testing")
        with ctx.make_guest(disk, case_dir, "boot1", network=True) as g:
            g.wait_boot()
            first = require_sentinel_line(g.sess.text, 0)
            assert_sentinel(
                first, txn="absent", sqlite3="present", db_sqlite="present",
                files_sqlite="present", reboot_pending="absent",
            )

            base_url = f"http://10.0.2.2:{port}"
            _assert_guest_current(
                g,
                f"{base_url}/channels/testing/{arch}/{platform}/{abi}/current",
                "/tmp/current",
                testing_initial,
                "testing",
                2,
                snap_b,
                info["release_sha_b"],
                "testing_rollback/testing-current",
            )

            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 0 or f"snapshot {snap_b}" not in out:
                raise AssertionError(
                    f"testing_rollback: testing update failed rc={rc} out={out!r}"
                )
            state_path, gen_dir = _cache_paths(info, "testing", 2, snap_b)
            state = parse_signed_state(_read_guest_file(g, state_path))
            if (
                state["channel"] != "testing"
                or state["arch"] != arch
                or state["platform"] != platform
                or state["abi"] != abi
                or state["sequence"] != 2
                or state["snapshot"] != snap_b
                or state["release_sha256"] != info["release_sha_b"]
                or state["index_sha256"] != testing_v["index_sha256"]
            ):
                raise AssertionError(f"testing_rollback: unexpected state: {state}")
            check_signed_sqlite(g, "testing_rollback/after-update")

            promote3 = pkg_release.promote(
                store, snap_a, 3, "testing", testing_key, trust, policy
            )
            if promote3["release_sha256"] != release_sha_a:
                raise AssertionError("testing_rollback: promotion changed release digest")

            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 0 or f"snapshot {snap_a}" not in out:
                raise AssertionError(
                    f"testing_rollback: seq3 update failed rc={rc} out={out!r}"
                )
            state_path3, gen_dir3 = _cache_paths(info, "testing", 3, snap_a)
            state3 = parse_signed_state(_read_guest_file(g, state_path3))
            if (
                state3["sequence"] != 3
                or state3["snapshot"] != snap_a
                or state3["release_sha256"] != release_sha_a
            ):
                raise AssertionError(f"testing_rollback: unexpected seq3 state: {state3}")
            hashes3 = _capture_cache_hashes(g, state_path3, gen_dir3)
            check_signed_sqlite(g, "testing_rollback/after-seq3")

            testing_path = _channel_current_path(store, info, "testing")
            seq3_pointer = testing_path.read_bytes()
            testing_path.write_bytes(testing_initial)
            rc, out, _ = g.run_cmd("ospkg -q update")
            if rc != 2 or "sequence rollback" not in out:
                raise AssertionError(
                    f"testing_rollback: rollback pointer update rc={rc} out={out!r}"
                )
            _assert_cache_unchanged(
                g, state_path3, gen_dir3, hashes3, "testing-rollback"
            )
            check_signed_sqlite(g, "testing_rollback/after-rollback-reject")

            testing_path.write_bytes(seq3_pointer)
            ctx.poweroff_and_fsck(g, disk, "signed_testing_rollback")
    finally:
        if not stopped:
            server.stop()

    with disk_view(disk, case_dir, "post0") as view:
        conf = view.read_text(REPO_CONF_PATH)
        if conf is None or conf.encode("utf-8") != repo_conf:
            raise AssertionError(f"testing_rollback: repo.conf mismatch: {conf!r}")
        state_local = (
            f"/var/lib/pkg/cache/signed-testing-{arch}-{platform}-{abi}.state"
        )
        state = parse_signed_state(view.read_text(state_local) or "")
        if (
            state["channel"] != "testing"
            or state["sequence"] != 3
            or state["snapshot"] != snap_a
            or state["release_sha256"] != release_sha_a
            or state["index_sha256"] != stable_v["index_sha256"]
        ):
            raise AssertionError(f"testing_rollback: disk state mismatch: {state}")
        gen_local = (
            f"/var/lib/pkg/cache/signed-gen-testing-{arch}-{platform}-{abi}-3-{snap_a}"
        )
        if not view.exists(gen_local + "/current"):
            raise AssertionError("testing_rollback: seq3 generation missing on disk")
        if view.exists(TXN_PATH):
            raise AssertionError("testing_rollback: unexpected txn.log")
        ctx.check_preinstalled_baseline_view(view, "testing_rollback/post")
        entries = parse_sentinel_text(view.read_text(SENTINEL_LOG) or "")
        if len(entries) != 1:
            raise AssertionError(f"testing_rollback: expected 1 sentinel line, got {entries}")
        assert_sentinel(entries[0], txn="absent", sqlite3="present")



CASES = [
    ("functional_preinstalled", case_functional_preinstalled),
    ("functional_uninstalled", case_functional_uninstalled),
    ("backup_post_swap", case_backup_post_swap),
    ("commit_mid", case_commit_mid),
    ("db_published", case_db_published),
    ("rollback_mid", case_rollback_mid),
    ("corrupted_backup", case_corrupted_backup),
    ("signed_channel_update_install", case_signed_channel_update_install),
    ("signed_testing_rollback", case_signed_testing_rollback),
]


def _read_baseline(image: Path, work_dir: Path) -> dict[str, object]:
    with disk_view(image, work_dir / "_baseline", "baseline") as view:
        payload = view.read("/bin/sqlite3")
        db_line = db_entry_line(view, "sqlite3")
        files = view.read(FILES_SQLITE_PATH)
        if payload is None:
            raise RuntimeError(f"preinstalled image {image} has no /bin/sqlite3")
        if db_line is None:
            raise RuntimeError(f"preinstalled image {image} has no sqlite3 db entry")
        if files is None:
            raise RuntimeError(f"preinstalled image {image} has no files/sqlite3.list")
        return {"payload": payload, "db_line": db_line, "files": files}


def run_e2e(args: argparse.Namespace) -> int:
    work_dir = Path(args.work_dir)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    run_dir = work_dir / f"run-{stamp}-{os.getpid()}"
    run_dir.mkdir(parents=True, exist_ok=True)

    preinstalled = Path(args.preinstalled_image)
    uninstalled = Path(args.uninstalled_image)
    for p in (preinstalled, uninstalled):
        if not p.is_file():
            print(f"[ospkg-v2-e2e] ERROR: missing prepared image: {p}", file=sys.stderr)
            return 2
    if not Path(args.firmware).is_file():
        print(f"[ospkg-v2-e2e] ERROR: missing firmware: {args.firmware}", file=sys.stderr)
        return 2
    before = {
        "preinstalled": sha256_file(preinstalled),
        "uninstalled": sha256_file(uninstalled),
    }

    dtb: Path | None = None
    if args.arch == "aarch64":
        dtb = Path(
            generate_diagnostic_dtb(
                args.qemu,
                str(run_dir / "dtb"),
                1,
                ram_mib=512,
                gic_version=2,
                extra_qemu_args=AARCH64_EXTRA,
            )
        )

    ctx = Ctx(args, run_dir, dtb)
    artifact_path = work_dir.parent / "artifact.json"
    if artifact_path.is_file():
        try:
            artifact = json.loads(artifact_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            artifact = {}
        if isinstance(artifact, dict) and isinstance(artifact.get("signed"), dict):
            ctx.signed = artifact["signed"]
    ctx.baseline = _read_baseline(preinstalled, run_dir)
    started = time.monotonic()
    selected = set(getattr(args, "case", None) or [])
    failures: list[tuple[str, str]] = []
    outcomes: list[dict[str, str]] = []
    print(f"[ospkg-v2-e2e] arch={args.arch} run_dir={run_dir}")

    changed = False
    try:
        for name, fn in CASES:
            if selected and name not in selected:
                continue
            print(f"[ospkg-v2-e2e] CASE {name} ...", flush=True)
            try:
                fn(ctx)
            except Exception as exc:
                tb = traceback.format_exc()
                (run_dir / f"{name}.failure.txt").write_text(tb, encoding="utf-8")
                failures.append((name, str(exc)))
                outcomes.append({"case": name, "status": "FAIL", "reason": str(exc)})
                print(f"[ospkg-v2-e2e] FAIL {name}: {exc}", flush=True)
                print(tb, file=sys.stderr, flush=True)
            else:
                outcomes.append({"case": name, "status": "PASS"})
                print(f"[ospkg-v2-e2e] PASS {name}", flush=True)
    finally:
        after = {
            "preinstalled": sha256_file(preinstalled),
            "uninstalled": sha256_file(uninstalled),
        }
        if before != after:
            changed = True
            print(
                "[ospkg-v2-e2e] ERROR: prepared source images changed: "
                f"before={before} after={after}",
                file=sys.stderr,
            )
        report_errors = [f"{n}: {e}" for n, e in failures]
        if changed:
            report_errors.append("prepared source images changed")
        ok = not changed and not failures
        write_suite_report(
            RunArchive(run_dir=run_dir),
            suite="ospkg-v2",
            argv=[],
            profile=os.environ.get("OS01_PROFILE", args.arch),
            session=None,
            started_monotonic=started,
            status="PASS" if ok else "FAIL",
            runner_exit_code=0 if ok else 1,
            errors=report_errors,
            cpu=1,
            memory_mib=512,
            firmware=args.firmware,
            image=preinstalled,
            image_sha256_before=before["preinstalled"],
            image_sha256_after=after["preinstalled"],
            count_unit="case",
            outcomes=outcomes,
            warn_only=True,
        )
    if changed:
        return 1

    if failures:
        print(f"[ospkg-v2-e2e] FAILED {len(failures)} case(s): {[n for n, _ in failures]}")
        return 1
    print(f"[ospkg-v2-e2e] ALL CASES PASSED ({args.arch})")
    return 0
