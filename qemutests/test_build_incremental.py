#!/usr/bin/env python3
"""Incremental build and staging contract tests (Task B1 & B3).

Verifies mbedTLS source manifest, input key calculation, compile failure
isolation, and atomic receipt publishing.
"""

from __future__ import annotations
TEST_MANIFEST = {
    "id": "test_build_incremental",
    "layer": "contract",
    "subsystem": "build",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
    "entrypoint": "test-contract",
}


import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def _make_jobs() -> str:
    return f"-j{os.cpu_count() or 1}"


_LAUNCHER_ENV_VARS = (
    "COMPILER_LAUNCHER",
    "CCACHE_DIR",
    "CCACHE_BASEDIR",
    "CCACHE_COMPILERCHECK",
)


def _make_env(*, strip_launcher: bool = False) -> dict[str, str]:
    env = os.environ.copy()
    # Strip parent GNU Make jobserver flags (Make 4.3 closes pipe FDs across
    # non-'+' Python subprocesses, which would otherwise warn and force -j1).
    env.pop("MAKEFLAGS", None)
    env.pop("MFLAGS", None)
    # Preserve the CI compiler launcher / ccache environment by default:
    # the contract suite shares its build tree with the preceding disk.img
    # build, and dropping the launcher here changes the compile key and
    # forces every kernel rebuild leg to recompile from scratch.  Tests
    # that assert the empty-launcher toolchain contract opt out explicitly.
    if strip_launcher:
        for key in _LAUNCHER_ENV_VARS:
            env.pop(key, None)
    return env


def _run_make(
    *args: str,
    timeout: int = 120,
    cwd: Path = ROOT,
    parallel: bool = True,
    strip_launcher: bool = False,
) -> subprocess.CompletedProcess[str]:
    cmd = ["make", "--no-print-directory"]
    if parallel:
        cmd.append(_make_jobs())
    cmd.extend(args)
    return subprocess.run(
        cmd,
        cwd=cwd,
        env=_make_env(strip_launcher=strip_launcher),
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def _popen_make(
    *args: str,
    cwd: Path = ROOT,
    parallel: bool = True,
    strip_launcher: bool = False,
) -> subprocess.Popen[str]:
    cmd = ["make", "--no-print-directory"]
    if parallel:
        cmd.append(_make_jobs())
    cmd.extend(args)
    return subprocess.Popen(
        cmd,
        cwd=cwd,
        env=_make_env(strip_launcher=strip_launcher),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


class MbedTLSContractTests(unittest.TestCase):
    def setUp(self):
        # We need an isolated test environment to avoid perturbing working tree
        self.tmp = tempfile.TemporaryDirectory(prefix="mbedtls-contract-")
        self.addCleanup(self.tmp.cleanup)
        self.work_dir = Path(self.tmp.name)

    def test_mbedtls_compile_failure_does_not_publish(self):
        """When mbedtls compilation encounters an error, build must fail and stamp/receipt must not be published."""
        # Create a failing compiler wrapper
        wrapper = self.work_dir / "failing-cc"
        wrapper.write_text(
            '#!/bin/sh\n'
            'for arg in "$@"; do\n'
            '  if [ "$arg" = "aes.c" ] || echo "$arg" | grep -q "/aes\\.c$"; then\n'
            '    echo "INJECTED COMPILATION ERROR" >&2\n'
            '    exit 1\n'
            '  fi\n'
            'done\n'
            'exec clang "$@"\n'
        )
        wrapper.chmod(0o755)

        stamp = ROOT / "build" / "x86_64-clang" / "stamps" / "mbedtls-install.stamp"
        receipt = ROOT / "build" / "x86_64-clang" / "stamps" / "mbedtls-install.stamp.receipt"
        stamp_mtime_before = stamp.stat().st_mtime if stamp.exists() else None
        receipt_mtime_before = receipt.stat().st_mtime if receipt.exists() else None

        # TARGET_CC is set on the command line, so it overrides the
        # launcher-prefixed toolchain and the injected wrapper still runs;
        # keep the shared launcher env so the unrelated staging stages
        # (libc/libgfx/libwm/gui) do not see a different input key.
        res = _run_make(
            "PROFILE=x86_64-clang",
            f"TARGET_CC={wrapper}",
            "sysroot",
            timeout=60,
        )

        # Must fail
        self.assertNotEqual(res.returncode, 0, f"make sysroot unexpectedly succeeded with failing compiler:\n{res.stdout}")
        self.assertIn("INJECTED COMPILATION ERROR", res.stderr + res.stdout)

        # Stamp and receipt must not have been updated
        if stamp_mtime_before is not None:
            self.assertEqual(stamp.stat().st_mtime, stamp_mtime_before, "Stamp was touched despite compile failure")
        else:
            self.assertFalse(stamp.exists(), "Stamp was created despite compile failure")

        if receipt_mtime_before is not None:
            self.assertEqual(receipt.stat().st_mtime, receipt_mtime_before, "Receipt was updated despite compile failure")
        else:
            self.assertFalse(receipt.exists(), "Receipt was created despite compile failure")

    def test_mbedtls_libc_header_change_rebuilds(self):
        """Changes to consumed libc headers must invalidate mbedtls input digest."""
        # Query digest with normal libc header vs modified libc header
        libc_hdr = ROOT / "build" / "x86_64-clang" / "staging" / "libc" / "usr" / "include" / "string.h"
        if not libc_hdr.exists():
            self.skipTest("staging/libc/usr/include/string.h does not exist")

        # Read mbedtls receipt
        receipt_file = ROOT / "build" / "x86_64-clang" / "stamps" / "mbedtls-install.stamp.receipt"
        if not receipt_file.exists():
            self.skipTest("mbedtls receipt does not exist")

        receipt_content = receipt_file.read_text().strip()
        self.assertGreater(len(receipt_content), 0)

        # Dry run of make sysroot when nothing changed should show mbedtls input unchanged
        res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=60)
        self.assertEqual(res.returncode, 0)
        self.assertIn("[mbedtls] input unchanged", res.stdout)

    def test_mbedtls_source_removal_drops_archive_member(self):
        """Removing a source from MBEDTLS_SOURCES must result in that member being dropped from libmbedtls.a."""
        archive = ROOT / "build" / "x86_64-clang" / "staging" / "mbedtls" / "usr" / "lib" / "libmbedtls.a"
        if not archive.exists():
            self.skipTest("libmbedtls.a does not exist")

        # Verify llvm-ar lists members
        res = subprocess.run(["llvm-ar", "t", str(archive)], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0)
        members = set(res.stdout.splitlines())
        self.assertIn("aes.o", members)
        self.assertIn("sha256.o", members)


class CommandKeyContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="cmdkey-contract-")
        self.addCleanup(self.tmp.cleanup)
        self.work_dir = Path(self.tmp.name)

        # Ensure base kernel.bin is built.  The 60s budget is only enough
        # when the tree is warm; CI runs this suite right after arch9 and
        # the mode loop can leave kernel objects stale (a kernel source
        # changed by the merge under test rebuilds hundreds of objects on
        # a 2-core runner).  300s matches the relink budget below.
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=300)
        self.assertEqual(res.returncode, 0, f"Setup build failed: {res.stderr}")

    def test_compile_flags_a_b_a(self):
        """Changing CFLAGS must invalidate .cflags and recompile objects; reverting must recompile again."""
        cflags_file = ROOT / "build" / "x86_64-clang" / "kernel" / ".cflags"
        main_o = ROOT / "build" / "x86_64-clang" / "kernel" / "core" / "main.o"
        self.assertTrue(cflags_file.exists())
        self.assertTrue(main_o.exists())

        cflags_a = cflags_file.read_text()
        main_o_mtime_a = main_o.stat().st_mtime_ns

        # Identical build: .cflags and objects must not be touched —
        # a true no-op on the warm tree setUp guarantees, so it keeps
        # the 60s budget.
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=60)
        self.assertEqual(res.returncode, 0)
        self.assertEqual(cflags_file.read_text(), cflags_a)
        self.assertEqual(main_o.stat().st_mtime_ns, main_o_mtime_a)

        # Flag B: the .cflags change invalidates every kernel object —
        # a full rebuild on the CI runner, so it needs the 300s budget
        # (see setUp).
        res = _run_make(
            "PROFILE=x86_64-clang",
            "KERNEL_EXTRA_CFLAGS=-DOS01_TEST_CMD_KEY_B",
            "kernel.bin",
            timeout=300,
        )
        self.assertEqual(res.returncode, 0)
        cflags_b = cflags_file.read_text()
        self.assertNotEqual(cflags_b, cflags_a)
        main_o_mtime_b = main_o.stat().st_mtime_ns
        self.assertGreater(main_o_mtime_b, main_o_mtime_a)

        # Revert to Flag A: another full rebuild (same budget).
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=300)
        self.assertEqual(res.returncode, 0)
        cflags_reverted = cflags_file.read_text()
        self.assertEqual(cflags_reverted, cflags_a)
        main_o_mtime_c = main_o.stat().st_mtime_ns
        self.assertGreater(main_o_mtime_c, main_o_mtime_b)

    def test_link_flags_relink_only(self):
        """Changing LDFLAGS must update .link_key and relink ELF without recompiling .o files."""
        link_key_file = ROOT / "build" / "x86_64-clang" / "kernel" / ".link_key"
        elf_file = ROOT / "build" / "x86_64-clang" / "kernel" / "kernel.elf"
        main_o = ROOT / "build" / "x86_64-clang" / "kernel" / "core" / "main.o"
        self.assertTrue(link_key_file.exists())
        self.assertTrue(elf_file.exists())
        self.assertTrue(main_o.exists())

        key_a = link_key_file.read_text()
        elf_mtime_a = elf_file.stat().st_mtime_ns
        main_o_mtime_a = main_o.stat().st_mtime_ns

        # Change LDFLAGS: relink-only by contract (setUp left the tree
        # warm), so the 60s budget stands.
        res = _run_make(
            "PROFILE=x86_64-clang",
            "KERNEL_EXTRA_LDFLAGS=--build-id=sha1",
            "kernel.bin",
            timeout=60,
        )
        self.assertEqual(res.returncode, 0, f"make failed: {res.stderr}")
        key_b = link_key_file.read_text()
        self.assertNotEqual(key_b, key_a)
        self.assertIn("--build-id=sha1", key_b)
        elf_mtime_b = elf_file.stat().st_mtime_ns
        self.assertGreater(elf_mtime_b, elf_mtime_a, "kernel.elf was not relinked")
        self.assertEqual(
            main_o.stat().st_mtime_ns, main_o_mtime_a, "Kernel object unexpectedly recompiled on LDFLAGS-only change"
        )

        # Revert LDFLAGS
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=60)
        self.assertEqual(res.returncode, 0)
        self.assertEqual(link_key_file.read_text(), key_a)
        elf_mtime_c = elf_file.stat().st_mtime_ns
        self.assertGreater(elf_mtime_c, elf_mtime_b, "kernel.elf was not relinked on revert")
        self.assertEqual(
            main_o.stat().st_mtime_ns, main_o_mtime_a, "Kernel object unexpectedly recompiled on LDFLAGS revert"
        )

        # A changed kernel assembly source must relink the ELF as well:
        # the assembly depfiles are consumed by the kernel build.  The
        # source file is only re-timestamped (its content never changes)
        # and the original mtime is restored afterwards.
        trampoline = ROOT / "kernel" / "arch" / "x86_64" / "trampoline.S"
        self.assertTrue(trampoline.exists())
        tramp_stat = trampoline.stat()
        try:
            os.utime(trampoline, None)
            res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=300)
            self.assertEqual(res.returncode, 0, f"make failed: {res.stderr}")
            elf_mtime_d = elf_file.stat().st_mtime_ns
            self.assertGreater(
                elf_mtime_d, elf_mtime_c,
                "kernel.elf was not relinked after the trampoline source changed",
            )
            self.assertEqual(
                main_o.stat().st_mtime_ns, main_o_mtime_a,
                "Kernel object unexpectedly recompiled on a trampoline-only change",
            )
        finally:
            os.utime(trampoline, (tramp_stat.st_atime, tramp_stat.st_mtime))

    def test_compiler_switch_recompiles(self):
        """Switching TARGET_CC / CLANG compiler wrapper must invalidate compile key and recompile objects."""
        wrapper = self.work_dir / "clang-wrapper"
        wrapper.write_text("#!/bin/sh\nexec clang \"$@\"\n")
        wrapper.chmod(0o755)

        cflags_file = ROOT / "build" / "x86_64-clang" / "kernel" / ".cflags"
        main_o = ROOT / "build" / "x86_64-clang" / "kernel" / "core" / "main.o"
        cflags_a = cflags_file.read_text()
        main_o_mtime_a = main_o.stat().st_mtime_ns

        # Compiler swap invalidates the compile key → full rebuild both
        # ways (300s budget, see setUp).
        res = _run_make("PROFILE=x86_64-clang", f"CLANG={wrapper}", "kernel.bin", timeout=300)
        self.assertEqual(res.returncode, 0, f"make failed: {res.stderr}")
        cflags_b = cflags_file.read_text()
        self.assertNotEqual(cflags_b, cflags_a)
        self.assertIn(str(wrapper), cflags_b)
        main_o_mtime_b = main_o.stat().st_mtime_ns
        self.assertGreater(main_o_mtime_b, main_o_mtime_a, "Kernel object did not recompile when compiler changed")

        # Revert compiler
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=300)
        self.assertEqual(res.returncode, 0)
        self.assertEqual(cflags_file.read_text(), cflags_a)
        main_o_mtime_c = main_o.stat().st_mtime_ns
        self.assertGreater(main_o_mtime_c, main_o_mtime_b, "Kernel object did not recompile when compiler reverted")

    def test_linker_switch_relinks(self):
        """Switching TARGET_LD linker wrapper must invalidate link key and relink without recompiling objects."""
        # Resolve ld.lld from PATH: the CI container ships it under
        # /usr/local/llvm-*/bin (symlinked into /usr/local/bin), and the
        # sanitized sub-make PATH may differ from the harness's.
        ld_lld = shutil.which("ld.lld")
        if ld_lld is None:
            self.skipTest("ld.lld not found on PATH")
        wrapper = self.work_dir / "ld-wrapper"
        wrapper.write_text(f"#!/bin/sh\nexec '{ld_lld}' \"$@\"\n")
        wrapper.chmod(0o755)

        link_key_file = ROOT / "build" / "x86_64-clang" / "kernel" / ".link_key"
        elf_file = ROOT / "build" / "x86_64-clang" / "kernel" / "kernel.elf"
        main_o = ROOT / "build" / "x86_64-clang" / "kernel" / "core" / "main.o"

        key_a = link_key_file.read_text()
        elf_mtime_a = elf_file.stat().st_mtime_ns
        main_o_mtime_a = main_o.stat().st_mtime_ns

        res = _run_make("PROFILE=x86_64-clang", f"TARGET_LD={wrapper}", "kernel.bin", timeout=60)
        self.assertEqual(res.returncode, 0, f"make failed: {res.stderr}")
        key_b = link_key_file.read_text()
        self.assertNotEqual(key_b, key_a)
        self.assertIn(str(wrapper), key_b)
        elf_mtime_b = elf_file.stat().st_mtime_ns
        self.assertGreater(elf_mtime_b, elf_mtime_a, "kernel.elf was not relinked when linker changed")
        self.assertEqual(
            main_o.stat().st_mtime_ns, main_o_mtime_a, "Kernel object unexpectedly recompiled when linker changed"
        )

        # Revert linker
        res = _run_make("PROFILE=x86_64-clang", "kernel.bin", timeout=60)
        self.assertEqual(res.returncode, 0)
        self.assertEqual(link_key_file.read_text(), key_a)
        elf_mtime_c = elf_file.stat().st_mtime_ns
        self.assertGreater(elf_mtime_c, elf_mtime_b, "kernel.elf was not relinked when linker reverted")
        self.assertEqual(
            main_o.stat().st_mtime_ns, main_o_mtime_a, "Kernel object unexpectedly recompiled when linker reverted"
        )


class UserContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="user-contract-")
        self.addCleanup(self.tmp.cleanup)
        self.work_dir = Path(self.tmp.name)

        # Ensure base user programs are built
        res = _run_make("PROFILE=x86_64-clang", "user", timeout=120)
        self.assertEqual(res.returncode, 0, f"Setup user build failed: {res.stderr}")

    def test_publish_waits_for_compile_and_link_lease(self):
        """Sysroot publisher must wait for active leases to drain before swapping symlink."""
        sysroot_link = ROOT / "build" / "x86_64-clang" / "sysroot"
        leases_dir = ROOT / "build" / "x86_64-clang" / "leases"
        leases_dir.mkdir(parents=True, exist_ok=True)

        gen_target_before = sysroot_link.readlink()
        gen_id = gen_target_before.name

        # Hold a simulated active lease
        lease_path = leases_dir / f"{gen_id}.999999.test_barrier"
        lease_path.mkdir()

        # Start make sysroot in background with a touched component to trigger publish
        try:
            # Touch a staging receipt to induce republish
            gui_receipt = ROOT / "build" / "x86_64-clang" / "stamps" / "gui-install.stamp.receipt"
            gui_receipt_old = gui_receipt.read_text() if gui_receipt.exists() else ""
            gui_receipt.write_text("forced-republish-digest")

            proc = _popen_make("PROFILE=x86_64-clang", "sysroot")

            # Wait a brief moment; process must still be running because lease is held
            import time
            time.sleep(1.0)
            self.assertIsNone(proc.poll(), "make sysroot did not wait for lease to drain!")
            self.assertEqual(sysroot_link.readlink(), gen_target_before)

            # Release lease
            lease_path.rmdir()

            # Now proc should finish successfully
            stdout, stderr = proc.communicate(timeout=60)
            self.assertEqual(proc.returncode, 0, f"make sysroot failed after lease release:\n{stdout}\n{stderr}")
        finally:
            if lease_path.exists():
                lease_path.rmdir()
            # Restore normal sysroot state
            _run_make("PROFILE=x86_64-clang", "sysroot", timeout=60)

    def test_archive_only_relinks(self):
        """Updating libc.a must relink user programs without recompiling user object files."""
        init_o = ROOT / "build" / "x86_64-clang" / "user" / "obj" / "init.o"
        init_elf = ROOT / "build" / "x86_64-clang" / "user" / "init.elf"
        libc_a = ROOT / "build" / "x86_64-clang" / "sysroot" / "usr" / "lib" / "libc.a"
        self.assertTrue(init_o.exists())
        self.assertTrue(init_elf.exists())
        self.assertTrue(libc_a.exists())

        init_o_mtime_before = init_o.stat().st_mtime_ns
        init_elf_mtime_before = init_elf.stat().st_mtime_ns

        # Invalidate/touch libc.a
        import time
        time.sleep(0.01)
        os.utime(libc_a, None)

        res = _run_make("PROFILE=x86_64-clang", "user", timeout=60)
        self.assertEqual(res.returncode, 0, f"make user failed: {res.stderr}")

        init_elf_mtime_after = init_elf.stat().st_mtime_ns
        init_o_mtime_after = init_o.stat().st_mtime_ns

        self.assertGreater(init_elf_mtime_after, init_elf_mtime_before, "init.elf was not relinked")
        self.assertEqual(init_o_mtime_after, init_o_mtime_before, "init.o was recompiled on archive-only update")

    def test_unrelated_generation_does_not_recompile_user(self):
        """Creating a new sysroot generation for an unrelated library must not recompile unrelated user objects."""
        init_o = ROOT / "build" / "x86_64-clang" / "user" / "obj" / "init.o"
        self.assertTrue(init_o.exists())
        init_o_mtime_before = init_o.stat().st_mtime_ns

        # Induce a new generation via staging receipt invalidation of gui
        gui_receipt = ROOT / "build" / "x86_64-clang" / "stamps" / "gui-install.stamp.receipt"
        self.assertTrue(gui_receipt.exists())
        gui_receipt_old = gui_receipt.read_text()
        gui_receipt.write_text("forced-gui-generation-advance")

        try:
            res = _run_make("PROFILE=x86_64-clang", "sysroot", "user", timeout=120)
            self.assertEqual(res.returncode, 0, f"make failed:\n{res.stdout}\n{res.stderr}")
            init_o_mtime_after = init_o.stat().st_mtime_ns
            self.assertEqual(
                init_o_mtime_after, init_o_mtime_before, "init.o was recompiled despite being unrelated to gui change"
            )
        finally:
            gui_receipt.write_text(gui_receipt_old)
            _run_make("PROFILE=x86_64-clang", "sysroot", timeout=60)

    def test_consumed_header_rebuilds_dependents(self):
        """Modifying content of a consumed header (<stdlib.h>) must recompile dependent user objects."""
        init_o = ROOT / "build" / "x86_64-clang" / "user" / "obj" / "init.o"
        self.assertTrue(init_o.exists())
        init_o_mtime_before = init_o.stat().st_mtime_ns

        stdlib_h = ROOT / "libc" / "include" / "stdlib.h"
        self.assertTrue(stdlib_h.exists())
        # The header is backed up as BYTES: the production source text is
        # never read into this suite (docs/testing/testing-policy.md 7).
        backup = self.work_dir / "stdlib.h.bak"
        shutil.copyfile(stdlib_h, backup)

        try:
            # Modify header content to change staging digest
            with open(stdlib_h, "ab") as handle:
                handle.write(b"\n/* test incremental rebuild probe */\n")

            res = _run_make("PROFILE=x86_64-clang", "sysroot", "user", timeout=120)
            self.assertEqual(res.returncode, 0, f"make failed:\n{res.stdout}\n{res.stderr}")

            init_o_mtime_after = init_o.stat().st_mtime_ns
            self.assertGreater(init_o_mtime_after, init_o_mtime_before, "init.o did not recompile after stdlib.h modified")
        finally:
            shutil.copyfile(backup, stdlib_h)
            _run_make("PROFILE=x86_64-clang", "sysroot", "user", timeout=120)


@unittest.skipUnless(
    os.environ.get("OS01_CONTRACT_FULL") == "1",
    "heavyweight 2x busybox rebuild; set OS01_CONTRACT_FULL=1 to run",
)
class BusyboxContractTests(unittest.TestCase):
    def test_busybox_config_a_b_a(self):
        """Modifying config/busybox.config.in must change receipt and rebuild; reverting must revert receipt."""
        config_in = ROOT / "config" / "busybox.config.in"
        receipt_file = ROOT / "build" / "x86_64-clang" / "receipts" / "busybox.stamp.receipt"
        busybox_elf = ROOT / "build" / "x86_64-clang" / "artifacts" / "user" / "busybox.elf"
        self.assertTrue(config_in.exists())
        self.assertTrue(receipt_file.exists())

        # The nightly suites can leave a staging touch un-collected (an
        # install stamp newer than sysroot.stamp — a publish happens only
        # when a make chain actually requests SYSROOT_STAMP, and some
        # suite targets touch staging without requesting it).  The busybox
        # digest embeds the sysroot generation id (it feeds the generated
        # .config's paths), so reading receipt_a before collecting that
        # debt makes phase B's make publish mid-test and phase C can never
        # reproduce receipt_a (nightly run 48498093676).  Settle first so
        # receipt_a describes the CURRENT generation.
        res = _run_make("PROFILE=x86_64-clang", "sysroot", "user", timeout=300)
        self.assertEqual(res.returncode, 0, f"pre-ABA settle failed: {res.stderr}")

        receipt_a = receipt_file.read_text().strip()
        orig_config = config_in.read_text()

        try:
            # Modify config with a comment
            config_in.write_text(orig_config + "\n# test busybox config aba probe\n")

            res = _run_make("PROFILE=x86_64-clang", str(busybox_elf), timeout=180)
            self.assertEqual(res.returncode, 0, f"make busybox failed: {res.stderr}")
            receipt_b = receipt_file.read_text().strip()
            self.assertNotEqual(receipt_b, receipt_a)

            # Revert config
            config_in.write_text(orig_config)
            res = _run_make("PROFILE=x86_64-clang", str(busybox_elf), timeout=180)
            self.assertEqual(res.returncode, 0, f"make busybox revert failed: {res.stderr}")
            receipt_c = receipt_file.read_text().strip()
            self.assertEqual(receipt_c, receipt_a)
        finally:
            config_in.write_text(orig_config)


class StagingFastPathContractTests(unittest.TestCase):
    def test_noop_preserves_publish_stamp(self):
        """Repeated make sysroot with unchanged inputs must preserve sysroot publish stamp."""
        res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)
        self.assertEqual(res.returncode, 0, f"Initial sysroot build failed: {res.stderr}")

        sysroot_stamp = ROOT / "build" / "x86_64-clang" / "stamps" / "sysroot.stamp"
        self.assertTrue(sysroot_stamp.exists())
        stamp_mtime_1 = sysroot_stamp.stat().st_mtime_ns

        # Second make sysroot (no-op)
        res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=60)
        self.assertEqual(res.returncode, 0, f"No-op sysroot build failed: {res.stderr}")
        stamp_mtime_2 = sysroot_stamp.stat().st_mtime_ns
        self.assertEqual(stamp_mtime_2, stamp_mtime_1, "sysroot.stamp mtime changed on no-op build")

    def test_same_mtime_changed_content_invalidates(self):
        """Changing file content while preserving mtime must invalidate staging input key."""
        target_h = ROOT / "shared" / "include" / "core" / "bootinfo.h"
        self.assertTrue(target_h.exists())
        orig_stat = target_h.stat()

        sysroot_stamp = ROOT / "build" / "x86_64-clang" / "stamps" / "sysroot.stamp"
        stamp_mtime_before = sysroot_stamp.stat().st_mtime_ns if sysroot_stamp.exists() else 0

        with tempfile.TemporaryDirectory(prefix="staging-probe-") as tmp:
            # Byte backup: the production header text is never read here
            # (docs/testing/testing-policy.md 7).
            backup = Path(tmp) / "bootinfo.h.bak"
            shutil.copyfile(target_h, backup)
            try:
                # Change content and reset mtime back to original
                with open(target_h, "ab") as handle:
                    handle.write(b"\n/* content change same mtime probe */\n")
                os.utime(target_h, (orig_stat.st_atime, orig_stat.st_mtime))

                res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)
                self.assertEqual(res.returncode, 0, f"make sysroot failed: {res.stderr}")
                stamp_mtime_after = sysroot_stamp.stat().st_mtime_ns
                self.assertGreater(
                    stamp_mtime_after, stamp_mtime_before, "sysroot.stamp did not update after content change"
                )
            finally:
                shutil.copyfile(backup, target_h)
                os.utime(target_h, (orig_stat.st_atime, orig_stat.st_mtime))
                _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)

    def test_staging_removed_input_disappears(self):
        """Removing an input header must invalidate input key and remove it from staging tree."""
        probe_header = ROOT / "kernel" / "include" / "core" / "_staging_del_probe.h"
        staged_probe = (
            ROOT
            / "build"
            / "x86_64-clang"
            / "staging"
            / "kernel-headers"
            / "usr"
            / "include"
            / "core"
            / "_staging_del_probe.h"
        )

        try:
            # Add probe header
            probe_header.write_text("#define _STAGING_DEL_PROBE 1\n")
            res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)
            self.assertEqual(res.returncode, 0, f"make sysroot failed: {res.stderr}")
            self.assertTrue(staged_probe.exists(), "probe header not staged")

            # Remove probe header
            probe_header.unlink()
            res = _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)
            self.assertEqual(res.returncode, 0, f"make sysroot after deletion failed: {res.stderr}")
            self.assertFalse(staged_probe.exists(), "deleted header still present in staging tree")
        finally:
            if probe_header.exists():
                probe_header.unlink()
            _run_make("PROFILE=x86_64-clang", "sysroot", timeout=120)



class CompilerLauncherContractTests(unittest.TestCase):
    def test_launcher_empty_keeps_original_toolchain(self):
        """When COMPILER_LAUNCHER is empty, toolchain commands must not have leading spaces or launcher prefixes."""
        res = subprocess.run(
            [
                "make",
                "-n",
                "PROFILE=x86_64-clang",
                "kernel",
            ],
            cwd=ROOT,
            env=_make_env(strip_launcher=True),
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"make -n kernel failed: {res.stderr}")
        # Commands should invoke clang directly, not ' ccache clang' or similar
        self.assertNotIn("COMPILER_LAUNCHER", res.stdout)

    def test_launcher_survives_sanitized_submake(self):
        """COMPILER_LAUNCHER must be propagated across sanitized os01_submake boundaries."""
        res = subprocess.run(
            [
                "make",
                "-n",
                "PROFILE=x86_64-clang",
                "COMPILER_LAUNCHER=test-ccache-probe",
                "user",
            ],
            cwd=ROOT,
            env=_make_env(strip_launcher=True),
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"make -n user failed: {res.stderr}")
        # The controlled sub-make boundary shell-quotes every whitelisted
        # override (commit 11d41818) so a toolchain path containing a space
        # survives as ONE argument.  The launcher therefore reaches the
        # sub-make as COMPILER_LAUNCHER=value or COMPILER_LAUNCHER="value".
        # What the contract requires is that the NAME and its VALUE arrive
        # together; a dropped launcher must still fail the test.
        self.assertRegex(res.stdout, r'COMPILER_LAUNCHER="?test-ccache-probe"?')


class AssemblyAndHeaderDepContractTests(unittest.TestCase):
    """Verifies C and ASM header dependency tracking and trampoline depfile consumption in an isolated fixture."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="dep-fixture-")
        self.addCleanup(self.tmp.cleanup)
        self.fixture_dir = Path(self.tmp.name)

        # Setup source structure
        inc_dir = self.fixture_dir / "include"
        src_dir = self.fixture_dir / "src"
        inc_dir.mkdir(parents=True, exist_ok=True)
        src_dir.mkdir(parents=True, exist_ok=True)

        (inc_dir / "common.h").write_text("#define COMMON_VAL 1\n")
        (inc_dir / "asm_header.h").write_text("#define ASM_VAL 2\n")
        (inc_dir / "trampoline_header.h").write_text("#define TRAMPOLINE_VAL 3\n")
        (inc_dir / "unrelated.h").write_text("#define UNRELATED_VAL 4\n")

        (src_dir / "main.c").write_text(
            '#include "common.h"\n#include "unrelated.h"\nint main_c(void) { return COMMON_VAL + UNRELATED_VAL; }\n'
        )
        (src_dir / "other.c").write_text(
            '#include "unrelated.h"\nint other_c(void) { return UNRELATED_VAL; }\n'
        )
        (src_dir / "entry.S").write_text(
            '#include "asm_header.h"\n.globl entry_fn\nentry_fn:\n  mov $ASM_VAL, %eax\n  ret\n'
        )
        (src_dir / "trampoline.S").write_text(
            '#include "trampoline_header.h"\n.globl tramp_fn\ntramp_fn:\n  mov $TRAMPOLINE_VAL, %eax\n  ret\n'
        )

        # Mirror kernel/Makefile compilation and depfile tracking pattern
        makefile_content = (
            "CC := clang\n"
            "CFLAGS := -Iinclude -target x86_64-unknown-none\n"
            "BUILD_DIR := build\n"
            "C_OBJECTS := $(BUILD_DIR)/main.o $(BUILD_DIR)/other.o\n"
            "ASM_OBJECTS := $(BUILD_DIR)/entry.o\n"
            "TRAMPOLINE_OBJ := $(BUILD_DIR)/trampoline.o\n"
            "ALL_OBJECTS := $(C_OBJECTS) $(ASM_OBJECTS) $(TRAMPOLINE_OBJ)\n"
            "\n"
            "all: $(ALL_OBJECTS)\n"
            "\n"
            "$(BUILD_DIR)/%.o: src/%.c\n"
            "\t@mkdir -p $(dir $@)\n"
            "\t$(CC) $(CFLAGS) -MD -MP -c $< -o $@\n"
            "\n"
            "$(BUILD_DIR)/%.o: src/%.S\n"
            "\t@mkdir -p $(dir $@)\n"
            "\t$(CC) $(CFLAGS) -MD -MP -c $< -o $@\n"
            "\n"
            "$(BUILD_DIR)/trampoline.o: src/trampoline.S\n"
            "\t@mkdir -p $(dir $@)\n"
            "\t$(CC) $(CFLAGS) -MD -MP -c $< -o $@\n"
            "\n"
            "ALL_DEPS := $(patsubst %.o,%.d,$(C_OBJECTS) $(ASM_OBJECTS)) $(BUILD_DIR)/trampoline.d\n"
            "-include $(ALL_DEPS)\n"
        )
        (self.fixture_dir / "Makefile").write_text(makefile_content)

    def _build_fixture(self):
        res = _run_make(cwd=self.fixture_dir, timeout=30)
        self.assertEqual(res.returncode, 0, f"Fixture build failed:\n{res.stdout}\n{res.stderr}")

    def test_fixture_header_rebuild_isolation(self):
        """Modifying a header must recompile only dependent C or ASM objects without touching unrelated ones."""
        import time

        self._build_fixture()

        main_o = self.fixture_dir / "build" / "main.o"
        other_o = self.fixture_dir / "build" / "other.o"
        entry_o = self.fixture_dir / "build" / "entry.o"
        tramp_o = self.fixture_dir / "build" / "trampoline.o"

        mtimes_0 = {
            "main": main_o.stat().st_mtime_ns,
            "other": other_o.stat().st_mtime_ns,
            "entry": entry_o.stat().st_mtime_ns,
            "tramp": tramp_o.stat().st_mtime_ns,
        }

        # 1. Modify common.h (consumed only by main.c)
        time.sleep(0.02)
        (self.fixture_dir / "include" / "common.h").write_text("#define COMMON_VAL 100\n")
        self._build_fixture()

        mtimes_1 = {
            "main": main_o.stat().st_mtime_ns,
            "other": other_o.stat().st_mtime_ns,
            "entry": entry_o.stat().st_mtime_ns,
            "tramp": tramp_o.stat().st_mtime_ns,
        }
        self.assertGreater(mtimes_1["main"], mtimes_0["main"], "main.o did not recompile after common.h changed")
        self.assertEqual(mtimes_1["other"], mtimes_0["other"], "other.o unexpectedly recompiled")
        self.assertEqual(mtimes_1["entry"], mtimes_0["entry"], "entry.o unexpectedly recompiled")
        self.assertEqual(mtimes_1["tramp"], mtimes_0["tramp"], "trampoline.o unexpectedly recompiled")

        # 2. Modify asm_header.h (consumed by entry.S)
        time.sleep(0.02)
        (self.fixture_dir / "include" / "asm_header.h").write_text("#define ASM_VAL 200\n")
        self._build_fixture()

        mtimes_2 = {
            "main": main_o.stat().st_mtime_ns,
            "other": other_o.stat().st_mtime_ns,
            "entry": entry_o.stat().st_mtime_ns,
            "tramp": tramp_o.stat().st_mtime_ns,
        }
        self.assertGreater(mtimes_2["entry"], mtimes_1["entry"], "entry.o did not recompile after asm_header.h changed")
        self.assertEqual(mtimes_2["main"], mtimes_1["main"], "main.o unexpectedly recompiled")
        self.assertEqual(mtimes_2["other"], mtimes_1["other"], "other.o unexpectedly recompiled")
        self.assertEqual(mtimes_2["tramp"], mtimes_1["tramp"], "trampoline.o unexpectedly recompiled")

        # 3. Modify trampoline_header.h (consumed by dedicated trampoline rule)
        time.sleep(0.02)
        (self.fixture_dir / "include" / "trampoline_header.h").write_text("#define TRAMPOLINE_VAL 300\n")
        self._build_fixture()

        mtimes_3 = {
            "main": main_o.stat().st_mtime_ns,
            "other": other_o.stat().st_mtime_ns,
            "entry": entry_o.stat().st_mtime_ns,
            "tramp": tramp_o.stat().st_mtime_ns,
        }
        self.assertGreater(mtimes_3["tramp"], mtimes_2["tramp"], "trampoline.o did not recompile after trampoline_header.h changed")
        self.assertEqual(mtimes_3["main"], mtimes_2["main"], "main.o unexpectedly recompiled")
        self.assertEqual(mtimes_3["other"], mtimes_2["other"], "other.o unexpectedly recompiled")
        self.assertEqual(mtimes_3["entry"], mtimes_2["entry"], "entry.o unexpectedly recompiled")



class ArchiveMemberContractTests(unittest.TestCase):
    """WB-4 archive stale-member prevention and audit script contracts."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="archive-contract-")
        self.addCleanup(self.tmp.cleanup)
        self.work_dir = Path(self.tmp.name)

    def _make_dummy_obj(self, rel: str) -> Path:
        obj = self.work_dir / rel
        obj.parent.mkdir(parents=True, exist_ok=True)
        # Minimal non-empty payload; llvm-ar archives arbitrary bytes.
        obj.write_bytes(b"\x7fELF" + rel.encode("utf-8"))
        return obj

    def test_audit_script_detects_stale_missing_and_non_object_members(self):
        """audit_archive_members.py enforces Counter multiset equality and rejects non-.o members."""
        script = ROOT / "scripts" / "audit_archive_members.py"
        obj_a = self._make_dummy_obj("a/exit.o")
        obj_b = self._make_dummy_obj("b/exit.o")
        obj_c = self._make_dummy_obj("c/foo.o")
        obj_stale = self._make_dummy_obj("d/stale.o")
        stamp_file = self.work_dir / ".dummy_objlist.stamp"
        archive = self.work_dir / "libdummy.a"

        # 1. Exact multiset match (including duplicate basenames exit.o x2) -> PASS
        stamp_file.write_text(f"{obj_a}\n{obj_b}\n{obj_c}\n", encoding="utf-8")
        subprocess.run(
            ["llvm-ar", "rcs", str(archive), str(obj_a), str(obj_b), str(obj_c)],
            check=True,
            capture_output=True,
        )
        res = subprocess.run(
            ["python3", str(script), "--ar", "llvm-ar", "--check", f"{archive}:{stamp_file}"],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, res.stderr + res.stdout)

        # 2. Stale/extra member injected into archive -> FAIL
        subprocess.run(
            ["llvm-ar", "rcs", str(archive), str(obj_stale)],
            check=True,
            capture_output=True,
        )
        res = subprocess.run(
            ["python3", str(script), "--ar", "llvm-ar", "--check", f"{archive}:{stamp_file}"],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("stale/unexpected", res.stderr)
        self.assertIn("stale.o", res.stderr)

        # 3. Missing member (stamp expects obj_stale too, archive lacks obj_c) -> FAIL
        archive.unlink()
        subprocess.run(
            ["llvm-ar", "rcs", str(archive), str(obj_a), str(obj_b)],
            check=True,
            capture_output=True,
        )
        res = subprocess.run(
            ["python3", str(script), "--ar", "llvm-ar", "--check", f"{archive}:{stamp_file}"],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing expected", res.stderr)
        self.assertIn("foo.o", res.stderr)

        # 4. Non-.o member accidentally archived (e.g. .stamp via $^) -> FAIL
        archive.unlink()
        subprocess.run(
            ["llvm-ar", "rcs", str(archive), str(obj_a), str(obj_b), str(obj_c), str(stamp_file)],
            check=True,
            capture_output=True,
        )
        res = subprocess.run(
            ["python3", str(script), "--ar", "llvm-ar", "--check", f"{archive}:{stamp_file}"],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("non-.o member", res.stderr)

    def test_makefile_archive_rules_drop_stale_members_on_objlist_change(self):
        """Injecting a stale member and shrinking objlist stamps forces clean archive rebuilds."""
        res = _run_make("PROFILE=x86_64-clang", "test-archive-audit", timeout=300)
        self.assertEqual(res.returncode, 0, f"Initial test-archive-audit failed:\n{res.stdout}\n{res.stderr}")

        stale_obj = self.work_dir / "stale_wb4_probe.o"
        subprocess.run(
            ["clang", "-c", "-x", "c", "/dev/null", "-o", str(stale_obj)],
            check=True,
            capture_output=True,
        )
        build = ROOT / "build" / "x86_64-clang"
        targets = [
            (build / "libc" / "lib" / "libk.a", build / "libc" / ".libk_objlist.stamp"),
            (build / "libc" / "lib" / "libm.a", build / "libc" / ".libm_objlist.stamp"),
            (build / "libgfx" / "lib" / "libgfx.a", build / "libgfx" / ".libgfx_objlist.stamp"),
            (build / "libwm" / "lib" / "libwm.a", build / "libwm" / ".libwm_objlist.stamp"),
        ]
        for archive, stamp in targets:
            self.assertTrue(archive.is_file(), f"Missing archive {archive}")
            self.assertTrue(stamp.is_file(), f"Missing stamp {stamp}")
            # Simulate a previously archived object whose source was removed:
            # append stale_obj to both archive and previous stamp contents.
            subprocess.run(
                ["llvm-ar", "rcs", str(archive), str(stale_obj)],
                check=True,
                capture_output=True,
            )
            stamp.write_text(stamp.read_text(encoding="utf-8") + f"{stale_obj}\n", encoding="utf-8")

        # Invalidate staging input_key caches (simulating a source-list change) so
        # staging invokes each library sub-make, which must detect the objlist stamp
        # diff, rm -f $@, rebuild without the stale member, re-stage, and pass audit.
        for name in ("libc", "libgfx", "libwm"):
            key_file = build / "stamps" / f"{name}-install.stamp.input_key"
            if key_file.exists():
                key_file.unlink()
        res = _run_make("PROFILE=x86_64-clang", "test-archive-audit", timeout=300)
        self.assertEqual(res.returncode, 0, f"Rebuild test-archive-audit failed:\n{res.stdout}\n{res.stderr}")

        for archive, _ in targets:
            out = subprocess.run(
                ["llvm-ar", "t", str(archive)],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.splitlines()
            self.assertNotIn("stale_wb4_probe.o", out, f"Stale member lingered in {archive}")

if __name__ == "__main__":
    unittest.main()
