#!/usr/bin/env python3
"""Sanitizer build contract + live probe evidence (roadmap P1 UBSan+KASan).

The contract this module pins:

  * the knobs exist, are validated, and are whitelisted across the
    controlled sub-make boundary;
  * an instrumented build re-keys its artifacts under the san-ubsan /
    san-kasan slugs, so an instrumented build can never share objects
    with the normal build;
  * the aarch64 profile rejects both knobs (x86-only first scope);
  * the sanitizer runtime TUs compile de-instrumented through object-
    specific rules, and the de-instrument flag spells each sanitizer kind
    explicitly (-fno-sanitize=address does NOT cover kernel-address);
  * the KASan low-VA exclusion list (uaccess, pmm_arch) and the head.S
    static zero-shadow tables + sanitizer boot entry are gated by the
    OS01_KASAN / OS01_UBSAN defines, so the normal build carries neither;
  * the probe fixture is only linked when KERNEL_SANITIZER_TEST selects it.

Every static property is read from BUILD OUTPUT: evaluated make
variables, the "make -n" command lines and the compiled kernel objects.
The suite never reads the text of a Makefile or of a kernel source file
(docs/testing/testing-policy.md section 7).

The live QEMU probe (both kernels boot; each violation report appears on
serial with its armed marker before it) runs only when
OS01_SANITIZER_LIVE=1 -- it builds two full instrumented images and runs
two QEMU boots, so plain host-side CI does not pay for it by default;
"make test-kernel-sanitizers" sets the variable.
"""
from __future__ import annotations
TEST_MANIFEST = {
    "id": "test_kernel_sanitizers",
    "layer": "contract",
    "subsystem": "kernel",
    "timing": "strict",
    "tier": "nightly",
    "scenarios": ["sanitizers.build.contract"],
    "entrypoint": "test-kernel-sanitizers-contract",
}


import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from qemutests.harness.build_probe import (
    compile_command,
    compile_probe,
    make_dry_run,
    make_var,
    object_symbols,
)

ROOT = Path(__file__).resolve().parents[1]

# The sanitizer knobs are x86-only (see the aarch64 rejection below).
KERNEL_PROFILE = "x86_64-clang"
AARCH64_PROFILE = "aarch64-clang"

PROFILE = os.environ.get("PROFILE", "x86_64-clang")
BUILD_DIR = ROOT / "build" / PROFILE


class SanitizerBuildContract(unittest.TestCase):
    """The sanitizer build contract, observed from build output only."""

    # -- helpers -------------------------------------------------
    def _project_make(self, *extra: str) -> subprocess.CompletedProcess:
        """Run the project makefile standalone (profile introspection)."""
        return subprocess.run(
            ["make", "--no-print-directory", "-f", "mk/project.mk", *extra],
            cwd=ROOT, capture_output=True, text=True, timeout=120)

    def _kernel_dry_run(self, *extra: str, profile: str = KERNEL_PROFILE) -> str:
        """The command lines the kernel build would run.

        "-B" keeps the answer independent of the build tree state: the
        whole dependency graph is printed, not only the stale part.
        """
        return make_dry_run(ROOT, "-B", "kernel.bin",
                            extra=[f"PROFILE={profile}", *extra])

    def _compile(self, dry_run: str, source: str, out_dir: Path) -> Path:
        """Compile one kernel TU with the build own flags."""
        command = compile_command(dry_run, source)
        self.assertTrue(command, f"the dry run must compile {source}")
        try:
            return compile_probe(command, source, out_dir, ROOT / "kernel")
        except RuntimeError as exc:
            self.fail(str(exc))

    # -- the contract --------------------------------------------
    def test_sanitizer_build_artifacts_match_contract(self):
        """The sanitizer build rules, read from the build output."""
        # -- 1. the knobs are validated and whitelisted ----------
        self.assertEqual(make_var(ROOT, "mk/project.mk", "KERNEL_UBSAN"), "0")
        self.assertEqual(make_var(ROOT, "mk/project.mk", "KERNEL_KASAN"), "0")
        self.assertEqual(make_var(ROOT, "mk/project.mk", "KERNEL_SANITIZER_TEST"),
                         "none")
        allowed = make_var(ROOT, "mk/project.mk", "OS01_SUBMAKE_ALLOWED").split()
        for knob in ("KERNEL_UBSAN", "KERNEL_KASAN", "KERNEL_SANITIZER_TEST"):
            self.assertIn(knob, allowed, knob)

        bad = self._project_make("KERNEL_UBSAN=2")
        self.assertNotEqual(bad.returncode, 0, "KERNEL_UBSAN=2 must be rejected")
        self.assertIn("must be 0 or 1", bad.stdout + bad.stderr)
        bad = self._project_make("KERNEL_SANITIZER_TEST=bogus")
        self.assertNotEqual(bad.returncode, 0,
                            "an unknown KERNEL_SANITIZER_TEST must be rejected")
        self.assertIn("is not one of", bad.stdout + bad.stderr)

        # -- 2. an instrumented build re-keys its artifacts -------
        for knob, slug in (("KERNEL_UBSAN", "san-ubsan"),
                           ("KERNEL_KASAN", "san-kasan")):
            self.assertEqual(
                make_var(ROOT, "mk/project.mk", "IMAGE_VARIANT", f"{knob}=1"),
                slug, knob)
            self.assertEqual(
                make_var(ROOT, "mk/project.mk", "KERNEL_VARIANT", f"{knob}=1"),
                slug, knob)
        normal_dir = make_var(ROOT, "mk/project.mk", "KERNEL_BUILD_DIR")
        ubsan_dir = make_var(ROOT, "mk/project.mk", "KERNEL_BUILD_DIR",
                             "KERNEL_UBSAN=1")
        kasan_dir = make_var(ROOT, "mk/project.mk", "KERNEL_BUILD_DIR",
                             "KERNEL_KASAN=1")
        self.assertNotEqual(normal_dir, ubsan_dir)
        self.assertNotEqual(normal_dir, kasan_dir)
        self.assertNotEqual(ubsan_dir, kasan_dir)

        # -- 3. the aarch64 profile rejects dual-open -----------------
        r = self._project_make(f"PROFILE={AARCH64_PROFILE}",
                               "KERNEL_UBSAN=1", "KERNEL_KASAN=1")
        self.assertNotEqual(r.returncode, 0,
                            "dual-open must be rejected on the aarch64 profile")
        self.assertIn("cannot be combined", r.stdout + r.stderr)

        # -- 4. the compile flags of each variant -----------------
        normal = self._kernel_dry_run()
        ubsan = self._kernel_dry_run("KERNEL_UBSAN=1")
        kasan = self._kernel_dry_run("KERNEL_KASAN=1")
        probe = self._kernel_dry_run("KERNEL_UBSAN=1", "KERNEL_SANITIZER_TEST=ubsan")

        normal_main = compile_command(normal, "core/main.c")
        self.assertTrue(normal_main, "the dry run must compile core/main.c")
        self.assertNotIn("-fsanitize=", normal_main)
        self.assertNotIn("-DOS01_UBSAN=1", normal_main)
        self.assertNotIn("-DOS01_KASAN=1", normal_main)

        ubsan_main = compile_command(ubsan, "core/main.c")
        self.assertIn("-fsanitize=undefined -fno-sanitize=object-size "
                      "-fno-sanitize=alignment -DOS01_UBSAN=1", ubsan_main)
        ubsan_runtime = compile_command(ubsan, "ubsan/ubsan.c")
        self.assertIn("-fno-sanitize=undefined", ubsan_runtime)
        self.assertNotIn("-fno-sanitize=kernel-address", ubsan_runtime)

        kasan_main = compile_command(kasan, "core/main.c")
        self.assertIn("-fsanitize=kernel-address -mllvm -asan-globals=1 ",
                      kasan_main)
        self.assertIn("-mllvm -asan-stack=0", kasan_main)
        self.assertIn("-DOS01_KASAN=1", kasan_main)
        kasan_late = compile_command(kasan, "sched/kthread.c")
        self.assertIn("-mllvm -asan-stack=1", kasan_late)
        # clang rejects -fsanitize=kernel-address on the freestanding
        # triple, so the KASan build must be retargeted.
        self.assertIn("--target=x86_64-unknown-linux-gnu", kasan_main)
        kasan_runtime = compile_command(kasan, "kasan/kasan.c")
        self.assertIn("-fno-sanitize=kernel-address", kasan_runtime)
        self.assertNotIn("-fno-sanitize=undefined", kasan_runtime)
        # The low-VA exclusion list is de-instrumented as well.
        for obj in ("arch/x86_64/memory/uaccess.c",
                    "arch/x86_64/memory/pmm_arch.c"):
            line = compile_command(kasan, obj)
            self.assertTrue(line, f"the dry run must compile {obj}")
            self.assertIn("-fno-sanitize=kernel-address", line, obj)

        # -- 5. the probe fixture is only linked on demand ---------
        self.assertNotIn("test_kernel_sanitizers", normal)
        self.assertIn("selftest/test_kernel_sanitizers.c", probe)
        self.assertIn("-DKERNEL_SANITIZER_TEST_UBSAN=1", probe)

        # -- 6. the shadow geometry has a single source -----------
        with tempfile.TemporaryDirectory(prefix="san-geometry-") as tmp:
            geometry = Path(tmp) / "geometry.c"
            geometry.write_text(
                "#include <kasan/kasan.h>\n"
                "_Static_assert(KASAN_SHADOW_OFFSET == 0xdffffc0000000000UL, "
                "\"shadow offset\");\n"
                "_Static_assert(KASAN_ZERO_FRAME_PA == 0x200000UL, "
                "\"zero frame pa\");\n"
                "_Static_assert(KASAN_SHADOW_PML4_INDEX == "
                "((KASAN_SHADOW_BASE >> 39) & 511), \"pml4 index derived\");\n"
            )
            r = subprocess.run(
                ["clang", "-fsyntax-only",
                 "-I", str(ROOT / "kernel" / "include"), str(geometry)],
                cwd=ROOT, capture_output=True, text=True, timeout=120)
            self.assertEqual(
                r.returncode, 0,
                "the KASan geometry probe must compile:\n" + r.stderr[-2000:])

        # -- 7. the gated code is really in (and out of) the build -
        sysroot = ROOT / "build" / KERNEL_PROFILE / "sysroot"
        if not (sysroot / "usr" / "include" / "stdint.h").is_file():
            self.skipTest("the profile sysroot is missing -- the compile "
                          "probes need it")

        with tempfile.TemporaryDirectory(prefix="san-probe-") as tmp:
            out_dir = Path(tmp)
            # head.S: the phase-1 shadow tables exist only under KASan,
            # and they call the sanitizer boot entry.
            head_kasan = self._compile(kasan, "arch/x86_64/head.S", out_dir)
            head_defined = object_symbols(head_kasan, defined_only=True)
            self.assertIn("__KASAN_PDPT", head_defined)
            self.assertIn("__KASAN_ZERO_FRAME", head_defined)
            self.assertIn("kasan_boot_entry", object_symbols(head_kasan))
            head_normal = self._compile(normal, "arch/x86_64/head.S", out_dir)
            self.assertNotIn("__KASAN_PDPT",
                             object_symbols(head_normal, defined_only=True))
            # The boot entry seeds the BSP percpu base before any
            # instrumented C runs ...
            boot = self._compile(kasan, "kasan/kasan_boot.c", out_dir)
            self.assertIn("kasan_boot_entry",
                          object_symbols(boot, defined_only=True))
            self.assertIn("percpu_init_bsp_early", object_symbols(boot))
            # ... and that seed reaches arch_set_percpu_base().
            percpu = self._compile(kasan, "percpu/percpu.c", out_dir)
            self.assertIn("arch_set_percpu_base", object_symbols(percpu))
            self.assertIn("bsp_boot_percpu",
                          object_symbols(percpu, defined_only=True))
            # The slab poison hooks and the arm gate.
            slab = self._compile(kasan, "memory/slab.c", out_dir)
            for hook in ("kasan_kmalloc", "kasan_kfree",
                         "kasan_kunpoison_page"):
                self.assertIn(hook, object_symbols(slab), hook)
            shadow = self._compile(kasan, "arch/x86_64/memory/kasan_shadow.c",
                                    out_dir)
            self.assertIn("kasan_poison_arm", object_symbols(shadow))
            # The normal build carries none of the poison hooks.
            slab_normal = self._compile(normal, "memory/slab.c", out_dir)
            self.assertNotIn("kasan_kmalloc", object_symbols(slab_normal))
            # The probe fixture is called from the kernel entry.
            main_probe = self._compile(probe, "core/main.c", out_dir)
            self.assertIn("sanitizer_probe_run", object_symbols(main_probe))


    def test_exclusion_manifest(self):
        """The sanitizer exclusion manifest drives per-object compile flags.

        The kernel sub-make reads the exclusion list through
        SANITIZER_EXCLUDE_FILE, so a temporary manifest can redirect the
        groups without touching the checked-in file.  Rejections must fail
        at parse time (make -n still evaluates $(error)), and a manifest
        change must move the .cflags fingerprint stamp so incremental
        rebuilds pick it up without a clean.
        """
        # -- 1. a nonexistent path is rejected at parse time --------
        bad_path_manifest = self._write_manifest(
            "SAN_RUNTIME_LIST :=\n"
            "SAN_LOW_VA_LIST := nosuch/path/file.c\n"
            "SAN_EARLY_STACK_LIST :=\n")
        bad_path = self._kernel_make(
            "KERNEL_KASAN=1",
            f"SANITIZER_EXCLUDE_FILE={bad_path_manifest}")
        self.assertNotEqual(bad_path.returncode, 0,
                            "a manifest path that does not exist must be "
                            "rejected")
        self.assertIn("does not exist", bad_path.stdout + bad_path.stderr)

        # -- 2. one object in two groups is rejected ----------------
        overlap_manifest = self._write_manifest(
            "SAN_RUNTIME_LIST :=\n"
            "SAN_LOW_VA_LIST := arch/x86_64/memory/uaccess.c\n"
            "SAN_EARLY_STACK_LIST := arch/x86_64/memory/uaccess.c\n")
        overlap = self._kernel_make(
            "KERNEL_KASAN=1",
            f"SANITIZER_EXCLUDE_FILE={overlap_manifest}")
        self.assertNotEqual(overlap.returncode, 0,
                            "an object claimed by two groups must be "
                            "rejected")
        self.assertIn("more than one group", overlap.stdout + overlap.stderr)

        # -- 3. a manifest-added low-VA object is de-instrumented ---
        full_runtime = ("SAN_RUNTIME_LIST := ubsan/ubsan.c kasan/kasan.c"
                        " kasan/kasan_boot.c"
                        " arch/x86_64/memory/kasan_shadow.c\n")
        low_va_manifest = self._write_manifest(
            full_runtime +
            "SAN_LOW_VA_LIST := arch/x86_64/memory/uaccess.c"
            " arch/x86_64/memory/pmm_arch.c arch/x86_64/memory/vmm.c\n"
            "SAN_EARLY_STACK_LIST :=\n")
        low_va_dry = self._kernel_make_dry(
            "KERNEL_KASAN=1",
            f"SANITIZER_EXCLUDE_FILE={low_va_manifest}")
        low_va_flags = compile_command(low_va_dry,
                                       "arch/x86_64/memory/vmm.c")
        self.assertTrue(low_va_flags,
                        "the dry run must compile arch/x86_64/memory/vmm.c")
        self.assertIn("-fno-sanitize=kernel-address", low_va_flags)

        # -- 4. a manifest change moves the .cflags stamp -----------
        base_dry = self._kernel_make_dry("KERNEL_KASAN=1")
        stamp_before = self._cflags_stamp_payload(base_dry)
        self.assertTrue(stamp_before, "the dry run must build .cflags")
        extended_manifest = self._write_manifest(
            full_runtime +
            "SAN_LOW_VA_LIST := arch/x86_64/memory/uaccess.c"
            " arch/x86_64/memory/pmm_arch.c\n"
            "SAN_EARLY_STACK_LIST := core/main.c\n")
        extended_dry = self._kernel_make_dry(
            "KERNEL_KASAN=1",
            f"SANITIZER_EXCLUDE_FILE={extended_manifest}")
        stamp_after = self._cflags_stamp_payload(extended_dry)
        self.assertNotEqual(stamp_before, stamp_after,
                            "a manifest change must invalidate the flags "
                            "stamp content")

        # -- 5. dropping a required object is rejected --------------
        no_uaccess_manifest = self._write_manifest(
            full_runtime +
            "SAN_LOW_VA_LIST := arch/x86_64/memory/pmm_arch.c\n"
            "SAN_EARLY_STACK_LIST :=\n")
        no_uaccess = self._kernel_make(
            "KERNEL_KASAN=1",
            f"SANITIZER_EXCLUDE_FILE={no_uaccess_manifest}")
        self.assertNotEqual(no_uaccess.returncode, 0,
                            "removing uaccess.c from the low-VA group must "
                            "fail the KASan build")

        # -- 6. the generated rules really de-instrument ------------
        sysroot = ROOT / "build" / KERNEL_PROFILE / "sysroot"
        if not (sysroot / "usr" / "include" / "stdint.h").is_file():
            self.skipTest("the profile sysroot is missing -- the compile "
                          "probes need it")
        with tempfile.TemporaryDirectory(prefix="san-exclude-") as tmp:
            out_dir = Path(tmp)
            kasan_dry = self._kernel_dry_run("KERNEL_KASAN=1")
            # The runtime object carries no asan callback references: the
            # manifest-generated rule dropped every enabled check kind.
            runtime_obj = self._compile(kasan_dry, "kasan/kasan.c", out_dir)
            undefined_runtime_symbols = (object_symbols(runtime_obj) -
                                         object_symbols(runtime_obj,
                                                        defined_only=True))
            self.assertNotIn("__asan_report_store1_noabort",
                             undefined_runtime_symbols)
            self.assertFalse(
                [s for s in undefined_runtime_symbols
                 if s.startswith("__asan_")],
                "the de-instrumented runtime must not reference asan "
                f"callbacks: {sorted(undefined_runtime_symbols)}")
            # A plain checked object keeps its callback references.
            slab_obj = self._compile(kasan_dry, "memory/slab.c", out_dir)
            self.assertTrue(
                [s for s in object_symbols(slab_obj)
                 if s.startswith("__asan_report")],
                "an instrumented object must still reference the report "
                "handlers")

    def test_global_registration_rejects_mixed_ctor(self):
        """A non-asan.module_ctor entry in .init_array.1 must fail the link."""
        with tempfile.TemporaryDirectory() as tmp:
            bad_c = Path(tmp) / "bad_ctor.c"
            bad_o = Path(tmp) / "bad_ctor.o"
            bad_c.write_text(
                "static void stray_ctor(void) {}\n"
                "__attribute__((section(\".init_array.1\"), used))\n"
                "void (*stray_ptr)(void) = stray_ctor;\n",
                encoding="utf-8",
            )
            subprocess.run(
                ["clang", "--target=x86_64-unknown-linux-gnu", "-c",
                 str(bad_c), "-o", str(bad_o)],
                check=True,
            )
            res = subprocess.run(
                ["make", "KERNEL_KASAN=1",
                 f"KERNEL_EXTRA_LDFLAGS={bad_o}",
                 str(BUILD_DIR / "artifacts" / "kernel" / "san-kasan" / "kernel.bin")],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0,
                                "mixed .init_array.1 ctor must be rejected")

    def test_arm_ubsan_profile(self):
        """ARM UBSan is allowed only on qemu-virt (default or explicit)."""
        def _query(extra_args):
            return subprocess.run(
                ["make", "-n", "-p", "PROFILE=aarch64-clang",
                 "KERNEL_UBSAN=1", *extra_args, "echo-vars"],
                cwd=ROOT, capture_output=True, text=True,
            )

        def _make_val(args, var):
            res = subprocess.run(
                ["make", "-s", "PROFILE=aarch64-clang", *args,
                 "-f", "Makefile", "-f", "-", "__print_var"],
                input=f"__print_var:\n\t@echo '$({var})'\n",
                cwd=ROOT, capture_output=True, text=True,
            )
            return res

        # Default and explicit qemu-virt must resolve identically to san-ubsan
        r_def_k = _make_val(["KERNEL_UBSAN=1"], "KERNEL_BUILD_DIR")
        r_virt_k = _make_val(["KERNEL_UBSAN=1", "AARCH64_PLATFORM=qemu-virt"],
                             "KERNEL_BUILD_DIR")
        r_def_i = _make_val(["KERNEL_UBSAN=1"], "DISK_IMG")
        r_virt_i = _make_val(["KERNEL_UBSAN=1", "AARCH64_PLATFORM=qemu-virt"],
                             "DISK_IMG")
        self.assertEqual(r_def_k.returncode, 0, r_def_k.stderr)
        self.assertEqual(r_def_k.stdout.strip(), r_virt_k.stdout.strip())
        self.assertEqual(r_def_i.stdout.strip(), r_virt_i.stdout.strip())
        self.assertIn("san-ubsan", r_def_k.stdout)
        self.assertIn("san-ubsan", r_def_i.stdout)

        # Reject rpi5, dragon-q8b, unknown, and dual-open at both layers
        bad_cases = (
            ["KERNEL_UBSAN=1", "AARCH64_PLATFORM=rpi5"],
            ["KERNEL_UBSAN=1", "AARCH64_PLATFORM=dragon-q8b"],
            ["KERNEL_UBSAN=1", "AARCH64_PLATFORM=unknown"],
            ["KERNEL_KASAN=1", "AARCH64_PLATFORM=rpi5"],
            ["KERNEL_KASAN=1", "AARCH64_PLATFORM=dragon-q8b"],
            ["KERNEL_KASAN=1", "AARCH64_PLATFORM=unknown"],
            ["KERNEL_UBSAN=1", "KERNEL_KASAN=1"],
        )
        for args in bad_cases:
            top = subprocess.run(
                ["make", "-n", "PROFILE=aarch64-clang", *args, "all"],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertNotEqual(top.returncode, 0, f"top-level accepted {args}")
            self.assertTrue(top.stderr.strip(), f"top-level silent on {args}")

            sub = subprocess.run(
                ["make", "-n", "-C", "kernel",
                 f"OS01_PROFILE_FILE={ROOT / 'mk/profiles/aarch64-clang.mk'}",
                 "PROFILE=aarch64-clang", *args, "all"],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertNotEqual(sub.returncode, 0, f"sub-make accepted {args}")
            self.assertTrue(sub.stderr.strip(), f"sub-make silent on {args}")

    def test_arm_shadow_geometry(self):
        """ARM64 KASan shadow endpoints stay canonical and non-overlapping."""
        offset = 0xdffffc0000000000
        mask = (1 << 64) - 1
        windows = (
            (0xffff000000000000, 0xffff000080000000),  # direct map / RAM / devices
            (0xffff800000000000, 0xffff800000200000),  # selftest VA
            (0xffff900000000000, 0xffff900001000000),  # FB
            (0xffff910000000000, 0xffff910000200000),  # cmd db
        )
        shadow_ranges = []
        for va_start, va_end in windows:
            s_lo = ((va_start >> 3) + offset) & mask
            s_hi = ((va_end >> 3) + offset) & mask
            self.assertGreaterEqual(s_lo, 0xffff000000000000)
            self.assertLess(s_lo, s_hi)
            shadow_ranges.append((s_lo, s_hi))
        for i in range(len(shadow_ranges)):
            for j in range(i + 1, len(shadow_ranges)):
                a0, a1 = shadow_ranges[i]
                b0, b1 = shadow_ranges[j]
                self.assertFalse(a0 < b1 and b0 < a1,
                                 f"shadow collision {(a0, a1)} vs {(b0, b1)}")

    def test_runtime_is_arch_neutral(self):
        """The KASan runtime core must not reach into x86 page tables.

        kasan.c talks to the architecture only through the arch contract:
        the shadow geometry constants live in <arch/kasan.h>, and the
        page-table diagnostics are an arch callback the runtime merely
        calls.  The runtime object therefore references neither kernel_map
        nor any x86 vmm symbol, and an instrumented object compiled with
        the real KASan command keeps the global stack-protector guard
        (no %fs: TLS reads anywhere in its disassembly).
        """
        sysroot = ROOT / "build" / KERNEL_PROFILE / "sysroot"
        if not (sysroot / "usr" / "include" / "stdint.h").is_file():
            self.skipTest("the profile sysroot is missing -- the compile "
                          "probes need it")
        kasan_dry = self._kernel_dry_run("KERNEL_KASAN=1")
        with tempfile.TemporaryDirectory(prefix="san-arch-neutral-") as tmp:
            out_dir = Path(tmp)
            runtime_obj = self._compile(kasan_dry, "kasan/kasan.c", out_dir)
            defined = object_symbols(runtime_obj, defined_only=True)
            undefined_runtime_symbols = object_symbols(runtime_obj) - defined
            self.assertNotIn("kernel_map", undefined_runtime_symbols,
                             "the runtime core must not read the x86 page "
                             "table root directly")
            self.assertNotIn("Phy_To_Virt", undefined_runtime_symbols)
            self.assertIn("arch_kasan_dump_shadow", undefined_runtime_symbols,
                          "the report path must delegate shadow diagnostics "
                          "to the arch callback")
            # The x86 KASan object must carry the global stack-protector
            # guard relocation -- a %fs: TLS read would mean the linux
            # triple retarget leaked the TLS guard back in.
            slab_obj = self._compile(kasan_dry, "memory/slab.c", out_dir)
            dis = subprocess.run(
                ["llvm-objdump", "-d", str(slab_obj)],
                capture_output=True, text=True, timeout=120, check=False)
            self.assertEqual(dis.returncode, 0, dis.stderr[-500:])
            self.assertNotIn("%fs:", dis.stdout,
                             "KASan objects must use the global "
                             "stack-protector guard, not %fs:")
            # The shadow offset constant is baked into the inline checks:
            # the disassembly must reference it (via the movabs/add shadow
            # computation), keeping compiler and runtime on one geometry.
            self.assertIn("dffffc0000000000", dis.stdout.lower(),
                          "instrumented code must compute shadow with the "
                          "arch offset constant")
    # -- manifest helpers -----------------------------------------
    def _write_manifest(self, body: str) -> str:
        """Write a temporary exclusion manifest, return its path."""
        with tempfile.NamedTemporaryFile(
                prefix="san-exclude-", suffix=".mk", mode="w",
                delete=False) as handle:
            handle.write(body)
        self.addCleanup(os.unlink, handle.name)
        return handle.name

    def _kernel_make(self, *extra: str) -> subprocess.CompletedProcess:
        """Run the kernel.bin graph standalone (parse-time validation)."""
        return subprocess.run(
            ["make", "--no-print-directory", "-n", "-B", "kernel.bin",
             "PROFILE=" + KERNEL_PROFILE, *extra],
            cwd=ROOT, capture_output=True, text=True, timeout=300)

    def _kernel_make_dry(self, *extra: str) -> str:
        result = self._kernel_make(*extra)
        return result.stdout + result.stderr

    @staticmethod
    def _cflags_stamp_payload(dry_run: str) -> str:
        """The content the build would stamp into $(BUILD_DIR)/.cflags."""
        for line in dry_run.splitlines():
            if ".cflags.new" in line and line.lstrip().startswith("printf"):
                return line
        return ""


class SanitizerLiveProbe(unittest.TestCase):
    """Live QEMU evidence -- opt-in via OS01_SANITIZER_LIVE=1."""

    @unittest.skipUnless(os.environ.get("OS01_SANITIZER_LIVE") == "1",
                         "set OS01_SANITIZER_LIVE=1 (or make "
                         "test-kernel-sanitizers) to build + boot")
    def test_complete_boot_matrix(self):
        injections = (
            ("x86_64-clang", "KERNEL_UBSAN=1", "ubsan",
             "[san-probe] armed:ubsan",
             "ubsan: signed integer add overflow at "
             "selftest/test_kernel_sanitizers.c",
             "[kernel panic] ubsan: undefined behavior detected"),
            ("x86_64-clang", "KERNEL_KASAN=1", "kasan",
             "[san-probe] armed:kasan",
             "heap redzone (past requested size)",
             "[kernel panic] kasan: invalid memory access detected"),
            ("x86_64-clang", "KERNEL_KASAN=1", "kasan-stack",
             "[san-probe] armed:kasan-stack",
             "stack/alloca redzone",
             "[kernel panic] kasan: invalid memory access detected"),
            ("x86_64-clang", "KERNEL_KASAN=1", "kasan-global",
             "[san-probe] armed:kasan-global",
             "global redzone (past object end)",
             "[kernel panic] kasan: invalid memory access detected"),
            ("aarch64-clang", "KERNEL_UBSAN=1", "ubsan",
             "[san-probe] armed:ubsan",
             "ubsan: signed integer add overflow at "
             "selftest/test_kernel_sanitizers.c",
             "[kernel panic] ubsan: undefined behavior detected"),
            ("aarch64-clang", "KERNEL_KASAN=1", "kasan",
             "[san-probe] armed:kasan",
             "heap redzone (past requested size)",
             "[kernel panic] kasan: invalid memory access detected"),
            ("aarch64-clang", "KERNEL_KASAN=1", "kasan-stack",
             "[san-probe] armed:kasan-stack",
             "stack/alloca redzone",
             "[kernel panic] kasan: invalid memory access detected"),
            ("aarch64-clang", "KERNEL_KASAN=1", "kasan-global",
             "[san-probe] armed:kasan-global",
             "global redzone (past object end)",
             "[kernel panic] kasan: invalid memory access detected"),
        )
        clean_cases = (
            ("x86_64-clang", "KERNEL_UBSAN=1", "none"),
            ("x86_64-clang", "KERNEL_KASAN=1", "none"),
            ("aarch64-clang", "KERNEL_UBSAN=1", "none"),
            ("aarch64-clang", "KERNEL_KASAN=1", "none"),
        )

        logs = {}
        for profile, knob, probe, armed, report, panic_line in injections:
            with self.subTest(profile=profile, knob=knob, probe=probe):
                log = self._run_case(profile, knob, probe)
                logs[(profile, knob, probe)] = log
                self.assertIn(armed, log, armed)
                self.assertIn(report, log, report)
                self.assertIn(panic_line, log, panic_line)
                self.assertLess(log.index(armed), log.index(report))
                self.assertLess(log.index(report), log.index("[kernel panic]"))
                if probe == "kasan-stack":
                    self.assertIn("alloca-ok", log)
                    self.assertLess(log.index("alloca-ok"), log.index(armed))
                if knob == "KERNEL_KASAN=1":
                    self.assertIn("WRITE of 1 byte(s) at ", log)

        for profile, knob, probe in clean_cases:
            with self.subTest(profile=profile, knob=knob, probe=probe):
                log = self._run_case(profile, knob, probe)
                logs[(profile, knob, probe)] = log
                self.assertIn("SAN_USER_OK", log)
                self.assertNotIn("[kernel panic]", log)
                self.assertNotIn("UBSAN:", log)
                self.assertNotIn("kasan: invalid memory access", log)
                self.assertNotIn("[aarch64-sync] FATAL", log)

        self.assertEqual(len(logs), 12)

    def _run_case(self, profile: str, knob: str, probe: str) -> str:
        variant = "ubsan" if knob == "KERNEL_UBSAN=1" else "kasan"
        self._build_probe(profile, probe, variant, knob)
        log = self._run_probe(profile, probe, variant, knob)
        archive_dir = ROOT / "build" / "sanitizer-matrix"
        archive_dir.mkdir(parents=True, exist_ok=True)
        (archive_dir / f"{profile}-san-{variant}-{probe}.log").write_text(log)
        return log

    def _build_probe(self, profile: str, test_name: str, variant: str, knob: str) -> None:
        subprocess.run(
            ["make", f"PROFILE={profile}",
             f"KERNEL_SANITIZER_TEST={test_name}", f"{knob}",
             str(ROOT / "build" / profile / "image" / f"san-{variant}" / "disk.img")],
            cwd=ROOT, check=True,
            stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)

    def _run_probe(self, profile: str, test_name: str, variant: str, knob: str) -> str:
        import time
        image = ROOT / "build" / profile / "image" / f"san-{variant}" / "disk.img"
        run_target = "run-aarch64-uefi" if profile == "aarch64-clang" else "run"
        timeout_s = 240 if profile == "aarch64-clang" else 120
        cmd = (
            f"make PROFILE={profile} {run_target} {knob} "
            f"KERNEL_SANITIZER_TEST={test_name} QEMU_IMAGE={image} DISPLAY=none"
        )
        proc = subprocess.Popen(
            ["sh", "-c", cmd],
            cwd=ROOT, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            start_new_session=True)
        os.set_blocking(proc.stdout.fileno(), False)
        chunks = []
        deadline = time.monotonic() + timeout_s
        last_send = 0.0
        try:
            while time.monotonic() < deadline:
                try:
                    data = proc.stdout.read(4096)
                except BlockingIOError:
                    data = None
                if data:
                    chunks.append(data.decode("utf-8", errors="replace"))
                    joined = "".join(chunks)
                    if test_name == "none" and "\nSAN_USER_OK" in joined:
                        break
                    if test_name != "none" and "[kernel panic]" in joined:
                        time.sleep(0.5)
                        break
                elif proc.poll() is not None:
                    break
                if test_name == "none" and time.monotonic() - last_send >= 2.0:
                    try:
                        proc.stdin.write(b'\necho SAN_USER_"OK"\n')
                        proc.stdin.flush()
                    except OSError:
                        pass
                    last_send = time.monotonic()
                time.sleep(0.2)
        finally:
            try:
                os.killpg(proc.pid, 15)
            except ProcessLookupError:
                pass
            try:
                rest, _ = proc.communicate(timeout=5)
                if rest:
                    chunks.append(rest.decode("utf-8", errors="replace"))
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(proc.pid, 9)
                except ProcessLookupError:
                    pass
                proc.wait(timeout=5)
        return "".join(chunks)


if __name__ == "__main__":
    unittest.main()
