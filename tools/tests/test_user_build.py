#!/usr/bin/env python3
"""Exercise user discovery/linking with real make, compiler and linker."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class UserBuildTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.user = self.root / 'user'
        self.user.mkdir()
        for src in (ROOT / 'user').glob('*'):
            if src.name == 'Makefile' or src.suffix == '.mk':
                shutil.copy(src, self.user / src.name)
        # D03: user/Makefile includes the Doom engine rules from
        # user/doom/engine.mk, so the fixture root has to carry that
        # directory or the include fails.  The rules themselves stay inert
        # here: the engine is gated on the userland capability, which the
        # fixture profile does not declare.
        (self.user / 'doom').mkdir(exist_ok=True)
        shutil.copy(ROOT / 'user' / 'doom' / 'engine.mk', self.user / 'doom' / 'engine.mk')
        # 41f9cfcf moved the startup objects into the libc tree: user/Makefile
        # links $(sysroot)/usr/lib/crt0.o and -T libc/arch/<arch>/user.ld, so
        # the fixture mirrors that contract instead of the retired in-user
        # crt0.S / linker.ld layout.  The link never executes here — a stub
        # crt0 object and the real linker script satisfy the prerequisites.
        self.lib = self.root / 'sysroot/usr/lib'
        self.lib.mkdir(parents=True)
        crt0_s = self.root / 'sysroot/crt0.S'
        crt0_s.write_text('.text\n.global _start\n_start:\n  jmp _start\n')
        subprocess.run(['clang', '-fPIE', '-c', str(crt0_s), '-o', str(self.lib / 'crt0.o')], check=True)
        libc_arch = self.root / 'libc/arch/x86_64'
        libc_arch.mkdir(parents=True)
        shutil.copy(ROOT / 'libc' / 'arch' / 'x86_64' / 'user.ld', libc_arch / 'user.ld')
        shutil.copy(ROOT / 'libc' / 'arch' / 'x86_64' / 'user-pie.ld', libc_arch / 'user-pie.ld')
        subprocess.run(['ar', 'rcs', str(self.lib / 'libc.a')], check=True)
        # user/Makefile also links the runtime link probe from
        # $(OS01_ROOT)/runtime/selftest/ and expects the root build to hand it
        # the user builtins archive (USER_RUNTIME_ARCHIVE).  Mirror that
        # contract: copy the real probe sources into the fixture tree and
        # build a one-symbol stub archive that defines __udivti3 so the probe
        # links like it does in the real build.
        probe_dir = self.root / 'runtime/selftest'
        probe_dir.mkdir(parents=True)
        shutil.copy(ROOT / 'runtime/selftest/user_udivti3_link_probe.c', probe_dir / 'user_udivti3_link_probe.c')
        shutil.copy(ROOT / 'runtime/selftest/udivti3_vectors.h', probe_dir / 'udivti3_vectors.h')
        stub_c = self.root / 'runtime/stub_udivti3.c'
        stub_c.write_text('unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b) { return b ? a : 1; }\n')
        stub_o = self.root / 'runtime/stub_udivti3.o'
        subprocess.run(['clang', '-fPIE', '-c', str(stub_c), '-o', str(stub_o)], check=True)
        self.runtime_archive = self.root / 'runtime/libos01-builtins.a'
        subprocess.run(['ar', 'rcs', str(self.runtime_archive), str(stub_o)], check=True)
        self.profile = self.root / 'profile.mk'
        self.profile.write_text(f'OS01_ROOT := {self.root}\nUSER_BUILD_DIR := {self.root}/out\nEFFECTIVE_CC := clang\nTARGET_LD := ld.lld\nOBJ_CPY := true\n')
        (self.user / 'hello.c').write_text('int main(void) { return 0; }\n')
        app = self.user / 'demo'
        app.mkdir()
        (app / 'app.mk').write_text('APP_SOURCES := main.c helper.c\nAPP_CFLAGS := -DAPP_VALUE=7\n')
        (app / 'value.h').write_text('#define VALUE 7\n')
        (app / 'main.c').write_text('int helper(void); int main(void) { return helper(); }\n')
        (app / 'helper.c').write_text('#include "value.h"\n#if APP_VALUE != 7\n#error missing app flags\n#endif\nint helper(void) { return VALUE; }\n')

    def make(self, *args, ok=True):
        result = subprocess.run(['make', '--no-print-directory', '-C', str(self.user),
                                 f'OS01_PROFILE_FILE={self.profile}',
                                 f'SYSROOT_GENERATION_DIR={self.root}/sysroot',
                                 f'USER_RUNTIME_ARCHIVE={self.runtime_archive}',
                                 *args],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if ok:
            self.assertEqual(result.returncode, 0, result.stdout)
        return result

    def test_multifile_and_flat_discovery_incremental_build(self):
        self.make('-j4', 'all')
        self.assertTrue((self.root / 'out/hello.elf').is_file())
        self.assertTrue((self.root / 'out/demo.elf').is_file(), 'app.mk program was not discovered')
        self.assertNotIn('clang ', self.make('all').stdout)
        header = self.user / 'demo/value.h'
        header.write_text('#define VALUE 8\n')
        stamp = (self.root / 'out/obj/demo/helper.o').stat().st_mtime + 2
        os.utime(header, (stamp, stamp))
        output = self.make('all').stdout
        self.assertIn('helper.c', output)
        self.assertNotIn('-c hello.c', output)
        (self.user / 'new.c').write_text('int main(void) { return 1; }\n')
        self.make('all')
        self.assertTrue((self.root / 'out/new.elf').is_file())

    def test_root_publication_and_packaging_discover_new_programs(self):
        wrapper = self.root / 'root.mk'
        wrapper.write_text(f'OS01_ROOT := {self.root}\nPROFILE_CAPABILITIES := userland\nUSER_ARTIFACT_DIR := {self.root}/artifacts\ninclude {ROOT}/mk/components/user.mk\ninclude {ROOT}/config/rootfs.mk\n.PHONY: show\nshow:\n\t@echo programs=$(USER_PROGRAMS)\n\t@echo files=$(ROOTFS_FILES)\n')
        result = subprocess.run(['make', '-f', str(wrapper), 'show'], cwd=self.root,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('programs=demo hello', result.stdout)
        self.assertIn(f'/bin/demo={self.root}/artifacts/demo.elf:0755', result.stdout)
        self.assertIn(f'/bin/hello={self.root}/artifacts/hello.elf:0755', result.stdout)

    def test_app_libraries_assembly_resources_and_flags_do_not_leak(self):
        app = self.user / 'demo'
        (app / 'main.c').write_text('int helper(void); int extra(void); int resource(void); int main(void) { return helper() + extra() + resource(); }\n')
        (self.root / 'extra.c').write_text('int extra(void) { return 1; }\n')
        subprocess.run(['clang', '-fPIE', '-c', str(self.root / 'extra.c'), '-o', str(self.root / 'extra.o')], check=True)
        subprocess.run(['ar', 'rcs', str(self.lib / 'libextra.a'), str(self.root / 'extra.o')], check=True)
        (app / 'resource.S').write_text('.text\n.global resource\nresource: mov $2, %eax; ret\n')
        with (app / 'app.mk').open('a') as manifest:
            manifest.write('APP_LDLIBS := -lextra\nifeq ($(USER_BUILD_CONTEXT),1)\nAPP_EXTRA_OBJS := $(OBJ_DIR)/demo/resource.o\n$(OBJ_DIR)/demo/resource.o: demo/resource.S\n\t@mkdir -p $(dir $@)\n\t$(EFFECTIVE_CC) $(CFLAGS) -c $< -o $@\nendif\n')
        plain = self.user / 'plain'
        plain.mkdir()
        (plain / 'app.mk').write_text('APP_SOURCES := main.c\n')
        (plain / 'main.c').write_text('#ifdef APP_VALUE\n#error flags leaked\n#endif\nint main(void) { return 0; }\n')
        self.make('-j4')
        self.assertTrue((self.root / 'out/plain.elf').is_file())
        self.assertTrue((self.root / 'out/demo.elf').is_file())

    def test_empty_manifest_is_rejected(self):
        (self.user / 'demo/app.mk').write_text('APP_LDLIBS := -lc\n')
        result = self.make('all', ok=False)
        self.assertNotEqual(result.returncode, 0, 'empty application accepted')
        self.assertIn('APP_SOURCES', result.stdout)

    def test_native_program_overrides_busybox_applet_except_sh(self):
        for name in ('cat', 'sh'):
            (self.user / f'{name}.c').write_text('int main(void) { return 0; }\n')
        wrapper = self.root / 'root.mk'
        wrapper.write_text(f'OS01_ROOT := {self.root}\nUSER_ARTIFACT_DIR := {self.root}/artifacts\ninclude {self.user}/apps.mk\ninclude {ROOT}/config/rootfs.mk\nshow:\n\t@echo files=$(ROOTFS_FILES)\n\t@echo links=$(ROOTFS_SYMLINKS)\n')
        result = subprocess.run(['make', '-f', str(wrapper), 'show'], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn(f'/bin/cat={self.root}/artifacts/cat.elf:0755', result.stdout)
        self.assertNotIn('/bin/cat=busybox', result.stdout)
        self.assertIn('/bin/sh=busybox', result.stdout)
        self.assertNotIn(f'/bin/sh={self.root}/artifacts/sh.elf', result.stdout)

    def test_incremental_rootfs_removes_deleted_programs(self):
        config = self.root / 'config'
        config.mkdir()
        shutil.copy(ROOT / 'config/rootfs.mk', config / 'rootfs.mk')
        artifacts = self.root / 'artifacts'
        artifacts.mkdir()
        # busybox.elf, dropbear.elf, ospkg.elf, sqlite3.elf, and dte.elf are the artifacts image.mk requires
        # outside USER_PROGRAMS (ROOTFS_MANIFEST_DEPS names them explicitly), and
        # config/rootfs.mk ships /etc/passwd from $(OS01_ROOT)/config/passwd — the
        # manifest recipe rejects a missing input, so the fixture mirrors both.
        for name in ('hello', 'demo', 'sh', 'busybox', 'dropbear', 'ospkg', 'sqlite3', 'dte'):
            (artifacts / f'{name}.elf').write_bytes(b'fixture')
        for name in ('kernel.bin', 'inittab'):
            (self.root / name).write_bytes(b'fixture')
        (config / 'passwd').write_bytes(b'fixture')
        (config / 'profile').write_bytes(b'fixture')
        # config/rootfs.mk also ships the default wallpaper from
        # $(OS01_ROOT)/assets/wallpapers/default.jpg; mirror that input so the
        # manifest recipe's existence check matches the real checkout.
        wallpaper = self.root / 'assets/wallpapers/default.jpg'
        wallpaper.parent.mkdir(parents=True)
        wallpaper.write_bytes(b'fixture')
        # config/rootfs.mk also ships default TTF fonts from
        # $(OS01_ROOT)/assets/fonts; mirror those inputs as well.
        fonts_dir = self.root / 'assets/fonts'
        fonts_dir.mkdir(parents=True)
        for name in ('sans.ttf', 'mono.ttf', 'cjk.ttf', 'icons.ttf', 'LICENSE'):
            (fonts_dir / name).write_bytes(b'fixture')
        wrapper = self.root / 'root.mk'
        wrapper.write_text(f'OS01_ROOT := {self.root}\nPROFILE_CAPABILITIES := rootfs\nPROFILE := fixture\nBUILD_DIR := {self.root}/build\nUSER_ARTIFACT_DIR := {artifacts}\nKERNEL_ARTIFACT := {self.root}/kernel.bin\nINITTAB_FILE := {self.root}/inittab\ninclude {self.user}/apps.mk\nUSER_ARTIFACTS := $(addprefix $(USER_ARTIFACT_DIR)/,$(addsuffix .elf,$(USER_PROGRAMS)))\ninclude {ROOT}/mk/components/image.mk\n.PHONY: FORCE\nFORCE:\n')
        manifest = self.root / 'build/image/rootfs.manifest'
        clean_env = {k: v for k, v in os.environ.items()
                     if k not in ('MAKEFLAGS', 'MFLAGS', 'GNUMAKEFLAGS')}
        def stage():
            result = subprocess.run(['make', '-f', str(wrapper), str(manifest)],
                                    cwd=self.root, env=clean_env, text=True,
                                    stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT)
            self.assertEqual(result.returncode, 0, result.stdout)
        stage()
        self.assertIn('/bin/hello', manifest.read_text())
        self.assertIn('/bin/demo', manifest.read_text())
        previous_mtime = manifest.stat().st_mtime_ns
        stage()
        self.assertEqual(manifest.stat().st_mtime_ns, previous_mtime, 'unchanged inputs restaged rootfs')
        (self.user / 'hello.c').unlink()
        (self.user / 'demo/app.mk').unlink()
        stage()
        self.assertNotIn('/bin/hello', manifest.read_text())
        self.assertNotIn('/bin/demo', manifest.read_text())
        self.assertFalse((self.root / 'build/image/rootfs.next/bin/demo').exists())

    def test_testd_rootfs_stages_tinycc_sysroot(self):
        config = self.root / 'config'
        config.mkdir()
        shutil.copy(ROOT / 'config/rootfs.mk', config / 'rootfs.mk')
        artifacts = self.root / 'artifacts'
        artifacts.mkdir()
        for name in (
            'hello', 'demo', 'sh', 'busybox', 'dropbear', 'ospkg', 'sqlite3', 'dte',
            'ldso',
        ):
            (artifacts / f'{name}.elf').write_bytes(b'fixture')
        for so in ('libc.so', 'libm.so', 'libgfx.so', 'libwm.so', 'libui.so'):
            (artifacts / so).write_bytes(b'fixture')
        for name in ('kernel.bin', 'inittab', 'sysroot.stamp'):
            (self.root / name).write_bytes(b'fixture')
        (config / 'passwd').write_bytes(b'fixture')
        (config / 'profile').write_bytes(b'fixture')
        wallpaper = self.root / 'assets/wallpapers/default.jpg'
        wallpaper.parent.mkdir(parents=True)
        wallpaper.write_bytes(b'fixture')
        fonts_dir = self.root / 'assets/fonts'
        fonts_dir.mkdir(parents=True)
        for name in ('sans.ttf', 'mono.ttf', 'cjk.ttf', 'icons.ttf', 'LICENSE'):
            (fonts_dir / name).write_bytes(b'fixture')
        # config/rootfs.mk in testd mode also ships the GUI catalog probe
        # descriptor/icon from $(OS01_ROOT)/user/gui_catalog_probe; mirror
        # those inputs like the wallpaper and fonts above.
        probe_dir = self.user / 'gui_catalog_probe'
        probe_dir.mkdir(parents=True)
        for name in ('sample.app', 'sample.argb'):
            shutil.copy(ROOT / 'user' / 'gui_catalog_probe' / name, probe_dir / name)

        pkg_root = self.root / 'pkg/packages'
        tcc_root = pkg_root / 'tinycc/tinycc'
        (tcc_root / 'bin').mkdir(parents=True)
        (tcc_root / 'usr/include').mkdir(parents=True)
        (tcc_root / 'usr/lib/tcc').mkdir(parents=True)
        (tcc_root / 'bin/tcc').write_bytes(b'tcc-bin')
        (tcc_root / 'usr/include/stdio.h').write_text('/* stdio */\n')
        (tcc_root / 'usr/lib/tcc/libtcc1.a').write_bytes(b'archive')
        stamp_dir = self.root / 'pkg/stamps'
        stamp_dir.mkdir(parents=True)
        (stamp_dir / 'tinycc.stamp').write_text('')

        wrapper = self.root / 'root.mk'
        wrapper.write_text(
            f'OS01_ROOT := {self.root}\n'
            f'PROFILE_CAPABILITIES := rootfs\n'
            f'PROFILE := fixture\n'
            f'OS01_TESTD := 1\n'
            f'IMAGE_VARIANT := testd\n'
            f'RUNTIME_TARGET_user := x86_64-unknown-none\n'
            f'SYSROOT_STAMP := {self.root}/sysroot.stamp\n'
            f'PKG_PKG_ROOT := {pkg_root}\n'
            f'PKG_STAMP_DIR := {stamp_dir}\n'
            f'BUILD_DIR := {self.root}/build\n'
            f'USER_ARTIFACT_DIR := {artifacts}\n'
            f'KERNEL_ARTIFACT := {self.root}/kernel.bin\n'
            f'INITTAB_FILE := {self.root}/inittab\n'
            f'include {self.user}/apps.mk\n'
            f'USER_ARTIFACTS := $(addprefix $(USER_ARTIFACT_DIR)/,$(addsuffix .elf,$(USER_PROGRAMS)))\n'
            f'include {ROOT}/mk/components/image.mk\n'
            f'.PHONY: FORCE\nFORCE:\n'
        )
        manifest = self.root / 'build/image/testd/rootfs.manifest'
        result = subprocess.run(
            ['make', '-f', str(wrapper), str(manifest)],
            cwd=self.root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        text_out = manifest.read_text()
        self.assertIn('file\t/bin/tcc\t', text_out)
        self.assertIn('\t0755\n', [line[line.rfind('\t'):] + '\n' for line in text_out.splitlines() if '/bin/tcc\t' in line])
        self.assertIn('file\t/usr/include/stdio.h\t', text_out)
        self.assertIn('file\t/usr/lib/tcc/libtcc1.a\t', text_out)

    def test_duplicate_program_name_is_rejected(self):
        (self.user / 'demo.c').write_text('int main(void) { return 0; }\n')
        result = self.make('all', ok=False)
        self.assertNotEqual(result.returncode, 0, 'ambiguous program name accepted')
        self.assertIn('duplicate', result.stdout.lower())

    def test_x86_pie_manifest_audit_and_cache(self):
        import sys
        sys.path.insert(0, str(ROOT / 'tools/tests'))
        from audit_user_pie import audit_elf_bytes

        self.make('-j4', 'all')
        for name in ('hello.elf', 'demo.elf', 'user_udivti3_link_probe.elf'):
            elf_path = self.root / 'out' / name
            errs = audit_elf_bytes(elf_path.read_bytes(), expect_pie=True)
            self.assertEqual(errs, [], f'{name} failed PIE audit: {errs}')

        # Unchanged second build must not recompile or relink
        second = self.make('all').stdout
        self.assertNotIn('clang ', second)
        self.assertNotIn('ld.lld ', second)

        # BusyBox is consumed from the materialized external package stage;
        # the legacy thirdpart adapter is gone.
        user_mk = (ROOT / 'mk/components/user.mk').read_text()
        self.assertIn('$(PKG_PKG_ROOT)/busybox/busybox/bin/busybox', user_mk)
        self.assertIn('$(PKG_STAMP_DIR)/busybox.stamp', user_mk)
        self.assertNotIn('thirdpart/busybox', user_mk)


if __name__ == '__main__':
    unittest.main()
