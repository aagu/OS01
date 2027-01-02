#!/usr/bin/env python3
"""Unit tests for incremental --only-repack mode in scripts/mk_pkg_repo.py (OSPKG-3)."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2  # noqa: E402


class MkPkgRepoIncrementalTests(unittest.TestCase):
    def _setup_fixture(self, tmp: Path) -> dict[str, Path]:
        build_dir = tmp / "build"
        art_dir = build_dir / "user" / "bin"
        art_dir.mkdir(parents=True)
        (art_dir / "alpha.elf").write_bytes(b"\x7fELF" + b"\x00" * 60 + b"alpha-v1")
        (art_dir / "beta.elf").write_bytes(b"\x7fELF" + b"\x00" * 60 + b"beta-v1")

        sysroot = tmp / "sysroot"
        sysroot.mkdir()
        src_root = tmp / "src"
        src_root.mkdir()
        (src_root / "LICENSE").write_text("MIT\n", encoding="utf-8")

        recipes_dir = tmp / "recipes"
        recipes_dir.mkdir()
        (recipes_dir / "alpha").mkdir()
        (recipes_dir / "alpha" / "recipe.json").write_text(
            json.dumps(
                {
                    "name": "alpha",
                    "version": "1.0.0",
                    "revision": 1,
                    "description": "Alpha test pkg",
                    "license": "MIT",
                    "license_file": "source/LICENSE",
                    "depends": [],
                    "files": [
                        {"from": "artifact/alpha.elf", "path": "/bin/alpha", "mode": "0755"}
                    ],
                }
            ),
            encoding="utf-8",
        )
        (recipes_dir / "beta").mkdir()
        (recipes_dir / "beta" / "recipe.json").write_text(
            json.dumps(
                {
                    "name": "beta",
                    "version": "1.0.0",
                    "revision": 1,
                    "description": "Beta test pkg",
                    "license": "MIT",
                    "license_file": "source/LICENSE",
                    "depends": [],
                    "files": [
                        {"from": "artifact/beta.elf", "path": "/bin/beta", "mode": "0755"}
                    ],
                }
            ),
            encoding="utf-8",
        )
        ext_cfg = tmp / "external.json"
        ext_cfg.write_text(json.dumps({"format": 1, "packages": {}}), encoding="utf-8")

        set_dir = tmp / "sets"
        set_dir.mkdir()
        (set_dir / "mini.json").write_text(
            json.dumps({"roots": ["alpha", "beta"], "require_init": False}),
            encoding="utf-8",
        )

        return {
            "build_dir": build_dir,
            "art_dir": art_dir,
            "sysroot": sysroot,
            "src_root": src_root,
            "recipes_dir": recipes_dir,
            "ext_cfg": ext_cfg,
            "set_dir": set_dir,
            "out": tmp / "repo",
            "out_full": tmp / "repo_full",
        }

    def _run_mk(
        self,
        fx: dict[str, Path],
        out: Path,
        *,
        only_repack: str | None = None,
    ) -> subprocess.CompletedProcess[str]:
        cmd = [
            sys.executable,
            str(ROOT / "scripts" / "mk_pkg_repo.py"),
            "--format", "2",
            "--build-dir", str(fx["build_dir"]),
            "--artifact-dir", str(fx["art_dir"]),
            "--sysroot", str(fx["sysroot"]),
            "--source-root", str(fx["src_root"]),
            "--recipes-dir", str(fx["recipes_dir"]),
            "--external-config", str(fx["ext_cfg"]),
            "--set-dir", str(fx["set_dir"]),
            "--set", "mini",
            "--arch", "x86_64",
            "--platform", "x86_64-uefi",
            "--profile", "x86_64-clang",
            "--abi", "x86_64-sysv",
            "--compression", "gzip",
            "--snapshot", "local-test-snap",
            "--channel", "local",
            "--output", str(out),
        ]
        if only_repack is not None:
            cmd.extend(["--only-repack", only_repack])
        return subprocess.run(cmd, capture_output=True, text=True, check=False)

    def test_only_repack_matches_full_build_and_cleans_stale_objects(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fx = self._setup_fixture(Path(td))
            r1 = self._run_mk(fx, fx["out"])
            self.assertEqual(r1.returncode, 0, r1.stderr)
            _meta1, recs1 = v2.parse_index_v2((fx["out"] / "INDEX.v2").read_bytes())
            by_name1 = {r["name"]: r for r in recs1}
            old_alpha_sha = by_name1["alpha"]["sha256"]
            old_beta_sha = by_name1["beta"]["sha256"]
            beta_ino = (fx["out"] / "objects" / "sha256" / old_beta_sha).stat().st_ino

            # Bump alpha revision only; leave beta untouched.
            alpha_recipe = fx["recipes_dir"] / "alpha" / "recipe.json"
            doc = json.loads(alpha_recipe.read_text(encoding="utf-8"))
            doc["revision"] = 2
            alpha_recipe.write_text(json.dumps(doc), encoding="utf-8")

            r2 = self._run_mk(fx, fx["out"], only_repack="alpha")
            self.assertEqual(r2.returncode, 0, r2.stderr)
            self.assertIn("incrementally repacked 1/2", r2.stdout)

            # Full rebuild into a fresh directory must match byte-for-byte.
            r_full = self._run_mk(fx, fx["out_full"])
            self.assertEqual(r_full.returncode, 0, r_full.stderr)
            self.assertEqual(
                (fx["out"] / "INDEX.v2").read_bytes(),
                (fx["out_full"] / "INDEX.v2").read_bytes(),
            )

            _meta2, recs2 = v2.parse_index_v2((fx["out"] / "INDEX.v2").read_bytes())
            by_name2 = {r["name"]: r for r in recs2}
            self.assertEqual(by_name2["alpha"]["revision"], 2)
            self.assertNotEqual(by_name2["alpha"]["sha256"], old_alpha_sha)
            self.assertEqual(by_name2["beta"]["sha256"], old_beta_sha)
            # Beta object was reused via hardlink (same inode) and old alpha object was removed.
            self.assertEqual(
                (fx["out"] / "objects" / "sha256" / old_beta_sha).stat().st_ino,
                beta_ino,
            )
            self.assertFalse((fx["out"] / "objects" / "sha256" / old_alpha_sha).exists())

    def test_only_repack_unknown_package_fails_and_missing_baseline_falls_back(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fx = self._setup_fixture(Path(td))
            bad = self._run_mk(fx, fx["out"], only_repack="does-not-exist")
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("not in set", bad.stderr)

            # Without existing baseline, falls back to full build cleanly.
            fb = self._run_mk(fx, fx["out"], only_repack="alpha")
            self.assertEqual(fb.returncode, 0, fb.stderr)
            self.assertIn("falling back to full build", fb.stderr)
            _meta, recs = v2.parse_index_v2((fx["out"] / "INDEX.v2").read_bytes())
            self.assertEqual(sorted(r["name"] for r in recs), ["alpha", "beta"])



    def test_ospkg_c_sources_have_no_escaped_literal_newlines(self) -> None:
        ospkg_dir = ROOT / "user" / "ospkg"
        bad: list[str] = []
        for src in sorted(ospkg_dir.glob("*.c")):
            for lineno, line in enumerate(src.read_text(encoding="utf-8").splitlines(), 1):
                if ("printf(" in line or "fprintf(" in line) and r'\\n' in line:
                    bad.append(f"{src.relative_to(ROOT)}:{lineno}: {line.strip()}")
        self.assertEqual(bad, [], f"escaped literal \\\\n found in printf/fprintf: {bad}")


    def test_pkginfo_replaces_optional_and_index_v2_unchanged(self) -> None:
        from tools.pkg import v2

        base_pkg = {
            "name": "libgfx",
            "version": "0.1.0",
            "revision": 2,
            "domain": "runtime",
            "arch": "x86_64",
            "platform": "any",
            "abi": "x86_64-sysv",
            "type": "lib",
            "reboot_required": False,
            "deps": [],
            "conflicts": [],
            "description": "gfx",
            "license": "OS01",
            "protected": False,
            "test_only": False,
            "license_files": [],
            "config_files": [],
            "instance_dirs": [],
            "services": [],
            "startup": [],
            "applets": [],
        }
        msha = "0" * 64
        # Without replaces: PKGINFO omits replaces= completely
        f_plain = v2.canonical_pkginfo(base_pkg, msha)
        self.assertNotIn("replaces", f_plain)
        raw_plain = v2.render_pkginfo(f_plain)
        self.assertNotIn(b"replaces=", raw_plain)
        self.assertEqual(v2.parse_pkginfo_bytes(raw_plain), f_plain)

        # With replaces: PKGINFO emits replaces=libgui and parses cleanly
        pkg_rep = dict(base_pkg, replaces=["libgui"])
        f_rep = v2.canonical_pkginfo(pkg_rep, msha)
        self.assertEqual(f_rep["replaces"], "libgui")
        raw_rep = v2.render_pkginfo(f_rep)
        self.assertIn(b"replaces=libgui\n", raw_rep)
        self.assertEqual(v2.parse_pkginfo_bytes(raw_rep), f_rep)

        # Self-replace is forbidden
        with self.assertRaises(v2.FormatError):
            v2.canonical_pkginfo(dict(base_pkg, replaces=["libgfx"]), msha)

        # INDEX.v2 stays strictly 14 columns
        self.assertEqual(len(v2.INDEX_COLUMNS), 14)

    def test_reuse_from_adds_platform_kernel_and_boot_packages(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            fx = self._setup_fixture(tmp)
            # Build a base aarch64/qemu-virt repo
            base_repo = tmp / "base_repo"
            proc_base = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "scripts" / "mk_pkg_repo.py"),
                    "--format", "2",
                    "--build-dir", str(fx["build_dir"]),
                    "--artifact-dir", str(fx["art_dir"]),
                    "--sysroot", str(fx["sysroot"]),
                    "--source-root", str(fx["src_root"]),
                    "--recipes-dir", str(fx["recipes_dir"]),
                    "--external-config", str(fx["ext_cfg"]),
                    "--set-dir", str(fx["set_dir"]),
                    "--set", "mini",
                    "--arch", "aarch64",
                    "--platform", "qemu-virt",
                    "--profile", "aarch64-clang",
                    "--abi", "aarch64-aapcs",
                    "--compression", "gzip",
                    "--snapshot", "local-test-snap",
                    "--channel", "local",
                    "--output", str(base_repo),
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(proc_base.returncode, 0, proc_base.stderr)
            _, base_recs = v2.parse_index_v2((base_repo / "INDEX.v2").read_bytes())
            base_by_name = {r["name"]: r for r in base_recs}

            kern = tmp / "kernel.elf"
            kern.write_bytes(b"\x7fELF" + b"\x00" * 60 + b"opi6-kernel")
            efi = tmp / "BOOTAA64.EFI"
            efi.write_bytes(b"MZ" + b"\x00" * 60 + b"opi6-efi")

            out_repo = tmp / "opi6plus_repo"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "scripts" / "mk_pkg_repo.py"),
                    "--format", "2",
                    "--build-dir", str(fx["build_dir"]),
                    "--arch", "aarch64",
                    "--platform", "opi6plus",
                    "--profile", "aarch64-clang",
                    "--abi", "aarch64-aapcs",
                    "--version", "0.1.0",
                    "--compression", "gzip",
                    "--snapshot", "local-test-snap",
                    "--channel", "local",
                    "--reuse-from", str(base_repo),
                    "--kernel-file", str(kern),
                    "--boot-file", str(efi),
                    "--output", str(out_repo),
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            meta, recs = v2.parse_index_v2((out_repo / "INDEX.v2").read_bytes())
            self.assertEqual(meta["target"], "aarch64-clang")
            self.assertEqual(meta["arch"], "aarch64")
            self.assertEqual(meta["platform"], "opi6plus")
            self.assertEqual(meta["abi"], "aarch64-aapcs")
            by_name = {r["name"]: r for r in recs}
            self.assertEqual(set(by_name), {"alpha", "beta", "boot-opi6plus", "kernel-opi6plus"})
            for reused in ("alpha", "beta"):
                self.assertEqual(by_name[reused]["sha256"], base_by_name[reused]["sha256"])
            self.assertEqual(by_name["kernel-opi6plus"]["type"], "kernel")
            self.assertEqual(by_name["kernel-opi6plus"]["platform"], "opi6plus")
            self.assertEqual(by_name["boot-opi6plus"]["type"], "boot")
            self.assertEqual(by_name["boot-opi6plus"]["platform"], "opi6plus")
            # Verify archived PKGINFO and paths inside the kernel/boot packages
            import tarfile

            def _read_pkginfo_and_paths(obj_path: Path) -> tuple[dict[str, str], set[str]]:
                with tarfile.open(obj_path, "r:gz") as tf:
                    info_raw = tf.extractfile("PKGINFO").read()  # type: ignore[union-attr]
                    names = {m.name for m in tf.getmembers()}
                return v2.parse_pkginfo_bytes(info_raw), names

            k_info, k_names = _read_pkginfo_and_paths(
                out_repo / "objects" / "sha256" / by_name["kernel-opi6plus"]["sha256"]
            )
            self.assertEqual(k_info["reboot_required"], "1")
            self.assertEqual(k_info["license"], "OS01")
            self.assertIn("rootfs/boot/KERNEL.ELF", k_names)
            b_info, b_names = _read_pkginfo_and_paths(
                out_repo / "objects" / "sha256" / by_name["boot-opi6plus"]["sha256"]
            )
            self.assertEqual(b_info["reboot_required"], "1")
            self.assertEqual(b_info["license"], "OS01")
            self.assertIn("rootfs/boot/EFI/BOOT/BOOTAA64.EFI", b_names)


if __name__ == "__main__":
    unittest.main()
