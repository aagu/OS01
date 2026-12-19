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
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from contextlib import contextmanager
from datetime import datetime, timezone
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
from qemutests.harness.process import ProcessSession  # noqa: E402
from qemutests.harness.qemu_cmd import (  # noqa: E402
    build_qemu_aarch64,
    build_qemu_x86,
)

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
    def __init__(self, argv: list[str], run_dir: Path, timeout: float, arch: str) -> None:
        self.arch = arch
        self.sess = ProcessSession(argv, run_dir, timeout, writable_stdin=True)
        self.seq = 0

    def __enter__(self) -> "Guest":
        self.sess.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.sess.close()

    def _send_line(self, line: str) -> None:
        data = line.encode("utf-8")
        chunk = 8 if self.arch == "aarch64" else 64
        delay = 0.05 if self.arch == "aarch64" else 0.005
        for i in range(0, len(data), chunk):
            self.sess.send(data[i:i + chunk])
            time.sleep(delay)

    def wait_boot(self) -> str:
        def pred(w: str) -> bool:
            if FATAL_RE.search(w):
                return True
            return (
                "built-in shell (ash)" in w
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
        end_re = re.compile(re.escape(end_tok) + r"(\d+)\r?\n")
        w = self.sess.wait_for(
            lambda w: FATAL_RE.search(w) or end_re.search(w) is not None
        )
        if not w:
            raise AssertionError(
                f"command timed out: {cmd}\nserial tail:\n" + self.sess.text[-2500:]
            )
        if FATAL_RE.search(w):
            raise AssertionError(f"fatal serial output during command {cmd!r}:\n" + w[-1800:])
        m = end_re.search(w)
        bpos = w.find(begin_tok)
        epos = w.find(end_tok)
        if not m or bpos < 0 or epos < 0 or epos < bpos:
            raise AssertionError(
                f"missing command markers for {cmd!r}:\n" + w[-1800:]
            )
        b_line_end = w.find("\n", bpos)
        if b_line_end < 0:
            b_line_end = bpos + len(begin_tok)
        out = w[b_line_end + 1:epos].replace("\r", "")
        out = out.strip("\n")
        rc = int(m.group(1))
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

    def make_guest(self, disk: Path, case_dir: Path, label: str) -> Guest:
        boot_dir = case_dir / label
        boot_dir.mkdir(parents=True, exist_ok=True)
        if self.arch == "aarch64":
            assert self.dtb is not None
            argv = build_qemu_aarch64(
                firmware=self.args.firmware,
                image=str(disk),
                cpus=1,
                dtb=str(self.dtb),
                snapshot=False,
                memory=512,
                qemu=self.args.qemu,
                extra=AARCH64_EXTRA,
                writable=True,
            )
        else:
            argv = build_qemu_x86(
                firmware=self.args.firmware,
                image=str(disk),
                smp=1,
                serial="stdio",
                snapshot=False,
                memory=512,
                qemu=self.args.qemu,
            )
        return Guest(argv, boot_dir, self.args.timeout, self.arch)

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

    rc, out, _ = guest.run_cmd("ospkg --local-repo " + LOCAL_REPO + " owner /bin/sqlite3")
    if rc != 0 or "/bin/sqlite3\tsqlite3\t" not in out:
        raise AssertionError(f"{label}: owner query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg --local-repo " + LOCAL_REPO + " files sqlite3")
    if rc != 0 or "/bin/sqlite3" not in out:
        raise AssertionError(f"{label}: files query failed rc={rc} out={out!r}")

    rc, out, _ = guest.run_cmd("ospkg --local-repo " + LOCAL_REPO + " verify")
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

        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " list")
        if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[installed\]", out):
            raise AssertionError(f"list (preinstalled): rc={rc} out={out!r}")

        check_online_sqlite(ctx, g, "functional_preinstalled/installed")

        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " remove sqlite3")
        if rc != 0:
            raise AssertionError(f"remove sqlite3 rc={rc} out={out!r}")
        rc, _, _ = g.run_cmd("test ! -e /bin/sqlite3")
        if rc != 0:
            raise AssertionError("remove sqlite3 did not delete /bin/sqlite3")
        rc, _, _ = g.run_cmd("test ! -e " + FILES_SQLITE_PATH)
        if rc != 0:
            raise AssertionError("remove sqlite3 did not delete files/sqlite3.list")
        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " verify")
        if rc != 0:
            raise AssertionError(f"verify after remove rc={rc} out={out!r}")

        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " install sqlite3")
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
    with disk_view(disk, case_dir, "pre0") as view:
        if view.exists("/bin/sqlite3"):
            raise AssertionError("functional_uninstalled: /bin/sqlite3 already present")
        if db_entry_line(view, "sqlite3") is not None:
            raise AssertionError("functional_uninstalled: sqlite3 already in installed.db")
        if view.exists(FILES_SQLITE_PATH):
            raise AssertionError("functional_uninstalled: files/sqlite3.list already present")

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
        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " list")
        if rc != 0 or not re.search(r"(?m)^sqlite3\s+.*\[available\]", out):
            raise AssertionError(f"list (uninstalled): rc={rc} out={out!r}")

        rc, out, _ = g.run_cmd("ospkg --local-repo " + LOCAL_REPO + " install sqlite3")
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
            "OSPKG_TEST_FAIL_AT=BACKUP_POST_SWAP ospkg --local-repo "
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
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg --local-repo "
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
            "OSPKG_TEST_FAIL_AT=DB_PUBLISHED ospkg --local-repo "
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
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg --local-repo "
            + LOCAL_REPO + " remove sqlite3"
        )
        if rc != 99:
            raise AssertionError(f"rollback_mid COMMIT_MID rc={rc}, expected 99; out={out!r}")
        rc, out, _ = g.run_cmd("OSPKG_TEST_FAIL_AT=ROLLBACK_MID ospkg recover")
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
            "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg --local-repo "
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


CASES = [
    ("functional_preinstalled", case_functional_preinstalled),
    ("functional_uninstalled", case_functional_uninstalled),
    ("backup_post_swap", case_backup_post_swap),
    ("commit_mid", case_commit_mid),
    ("db_published", case_db_published),
    ("rollback_mid", case_rollback_mid),
    ("corrupted_backup", case_corrupted_backup),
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
    ctx.baseline = _read_baseline(preinstalled, run_dir)
    selected = set(getattr(args, "case", None) or [])
    failures: list[tuple[str, str]] = []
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
                print(f"[ospkg-v2-e2e] FAIL {name}: {exc}", flush=True)
                print(tb, file=sys.stderr, flush=True)
            else:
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
    if changed:
        return 1

    if failures:
        print(f"[ospkg-v2-e2e] FAILED {len(failures)} case(s): {[n for n, _ in failures]}")
        return 1
    print(f"[ospkg-v2-e2e] ALL CASES PASSED ({args.arch})")
    return 0
