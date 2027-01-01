#!/usr/bin/env python3
"""Assert the minimal SDK export contains target headers + libc runtime only."""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.tests.audit_user_pie import EM_AARCH64, EM_X86_64, audit_elf_bytes  # noqa: E402

SDK_MACHINE = {
    "x86_64-clang": ("x86_64-unknown-none", "x86_64-sysv", "x86_64", "Advanced Micro Devices X86-64"),
    "aarch64-clang": ("aarch64-none-elf", "aarch64-aapcs", "aarch64", "AArch64"),
}
FORBIDDEN = ("gui-libs", "libgfx", "libwm", "sqlite", "mbedtls", "zstd", "lz4", "zlib", "dropbear", "doom", "tinycc", "busybox")


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


class MinimalSdkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        for profile in SDK_MACHINE:
            proc = subprocess.run(
                ["make", "pkg-sdk", f"PROFILE={profile}"],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=900,
            )
            if proc.returncode != 0:
                raise AssertionError(f"make pkg-sdk PROFILE={profile} failed:\n{proc.stdout}\n{proc.stderr}")

    def _check_profile(self, profile: str) -> None:
        target, abi, arch_dir, machine = SDK_MACHINE[profile]
        sdk_dir = ROOT / "build" / profile / "pkg" / "sdk"
        manifest_path = sdk_dir / "sdk.json"
        self.assertTrue(manifest_path.is_file(), manifest_path)
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(data["profile"], profile)
        self.assertEqual(data["target"], target)
        self.assertEqual(data["abi"], abi)
        self.assertIsInstance(data["toolchain"], str)
        self.assertIn("clang", data["toolchain"])
        self.assertEqual(data["linker_script"], "usr/lib/user-pie.ld")
        archive = Path(data["archive"])
        self.assertFalse(archive.is_absolute(), "archive path must be relative to sdk.json")
        archive_path = (sdk_dir / archive).resolve()
        self.assertEqual(archive_path.parent, sdk_dir.resolve())
        self.assertTrue(archive_path.is_file())
        self.assertEqual(_sha256(archive_path), data["archive_sha256"])
        with tarfile.open(archive_path, "r:") as listing:
            self.assertEqual(set(data["files"]), {m.name for m in listing.getmembers()})

        with tarfile.open(archive_path, "r:") as tar:
            names = tar.getnames()
            self.assertEqual(names, sorted(names))
            for required in ("usr/lib/crt0.o", "usr/lib/libc.a", "usr/lib/libm.a",
                             "usr/lib/libc.so", "usr/lib/libm.so",
                             "usr/lib/user-pie.ld", "usr/lib/user-dynamic.mk"):
                self.assertIn(required, names)
            self.assertTrue(any(n.startswith("usr/include/") and n.endswith(".h") for n in names))
            self.assertIn("usr/include/stdint.h", names)
            for forbidden in FORBIDDEN:
                hits = [n for n in names if forbidden in n.lower()]
                self.assertEqual(hits, [], f"{profile}: SDK contains forbidden third-party/GUI files: {hits[:5]}")
            gui_hits = [n for n in names if "/gui/" in n or n.endswith("/gfx.h") and "uapi/" not in n and "driver/" not in n]
            self.assertEqual(gui_hits, [], f"{profile}: SDK contains GUI headers: {gui_hits[:5]}")
            self.assertNotIn("usr/lib/libk.a", names)
            expected_ld = (ROOT / "libc" / "arch" / arch_dir / "user-pie.ld").read_bytes()
            self.assertEqual(tar.extractfile("usr/lib/user-pie.ld").read(), expected_ld)
            with tempfile.TemporaryDirectory() as tmp:
                tar.extract("usr/lib/crt0.o", tmp)
                crt0 = Path(tmp) / "usr/lib/crt0.o"
                readelf = subprocess.run(
                    ["llvm-readelf", "-h", str(crt0)], capture_output=True, text=True, check=True
                ).stdout
                self.assertIn(machine, readelf)
                for library in ("libc.so", "libm.so"):
                    path = f"usr/lib/{library}"
                    tar.extract(path, tmp)
                    elf = subprocess.check_output(["llvm-readelf", "-hd", str(Path(tmp) / path)], text=True)
                    self.assertIn(machine, elf)
                    self.assertIn(f"[/lib/{library}]", elf)

                # The bare-metal AArch64 driver defaults to -Bstatic. Check the
                # actual link, including a function pointer initialized from libc.
                tar.extract("usr/lib/user-dynamic.mk", tmp)
                Path(tmp, "probe.c").write_text(
                    "extern int puts(const char *);\n"
                    "extern double sqrt(double);\n"
                    "int (*print_line)(const char *) = puts;\n"
                    "int main(int argc, char **argv) { return print_line(argv[0]) + (int)sqrt(argc); }\n"
                )
                subprocess.run(["make", "-f", "-", "SDK_ROOT=.", f"TARGET={target}"],
                               cwd=tmp, check=True, text=True, input=(
                                   "include usr/lib/user-dynamic.mk\n"
                                   "probe: probe.c\n"
                                   "\tclang --target=$(TARGET) -fuse-ld=lld -fPIE -ffreestanding "
                                   "$(OS01_DYNAMIC_LDFLAGS) $< -lc -lm -o $@\n"
                               ))
                probe = Path(tmp, "probe")
                elf = subprocess.check_output(["llvm-readelf", "-ld", str(probe)], text=True)
                self.assertIn("/lib/ld.so", elf)
                for library in ("libc.so", "libm.so"):
                    self.assertIn(f"[/lib/{library}]", elf)
                arch = EM_AARCH64 if arch_dir == "aarch64" else EM_X86_64
                self.assertEqual(audit_elf_bytes(probe.read_bytes(), machine=arch, allow_dynamic=True), [])

    def test_x86_64_sdk(self) -> None:
        self._check_profile("x86_64-clang")

    def test_aarch64_sdk(self) -> None:
        self._check_profile("aarch64-clang")


if __name__ == "__main__":
    unittest.main(verbosity=2)
