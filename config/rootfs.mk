# config/rootfs.mk — version-controlled disk-image input manifest (spec:
# "Rootfs manifest"). Programs use the shared discovery list. sh.c is built
# for development, while /bin/sh remains the BusyBox applet.
# Explicit empty/layout directories for the legacy manifest path.  The
# compositor derives its own directory set from the selected packages; legacy
# manifests emit these rows so mkdisk no longer hardcodes them.
ROOTFS_DIRS := /bin /home /root /etc /etc/dropbear /opt /opt/test /opt/test/m1lib /opt/test/m1env /tmp /var/run
# Flavor-aware program filter: the userspace-test image carries the ARCH-6
# fsstress program (its suite boots this image and injects a test.plan step);
# the capacity fixture keeps its own CAPACITY_TEST variant (compile-time
# OS01_NOFILE_CAPACITY); the plain product rootfs ships neither stress
# program.
ROOTFS_USER_PROGRAMS := $(if $(filter 1,$(OS01_USERSPACE_TEST)),$(filter-out sh test_arch10_capacity test_curl_tls usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS)),$(if $(filter 1,$(CAPACITY_TEST)),$(filter-out sh test_arch6_fsstress test_curl_tls usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS)),$(filter-out sh test_arch10_capacity test_arch6_fsstress test_curl_tls usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS))))
ROOTFS_FILES := $(foreach p,$(ROOTFS_USER_PROGRAMS),/bin/$(p)=$(USER_ARTIFACT_DIR)/$(p).elf:0755) \
                /bin/os01-sh=$(USER_ARTIFACT_DIR)/sh.elf:0755 \
                /bin/busybox=$(USER_ARTIFACT_DIR)/busybox.elf:0755 \
                /bin/dropbear=$(USER_ARTIFACT_DIR)/dropbear.elf:0755 \
                /bin/ospkg=$(USER_ARTIFACT_DIR)/ospkg.elf:0755 \
                /bin/sqlite3=$(USER_ARTIFACT_DIR)/sqlite3.elf:0755 \
                /bin/dte=$(USER_ARTIFACT_DIR)/dte.elf:0755 \
                /etc/inittab=$(INITTAB_FILE):0644 \
                /etc/passwd=$(OS01_ROOT)/config/passwd:0644 \
                /etc/profile=$(OS01_ROOT)/config/profile:0644
# Interpreter RUNTIME: ships in every x86_64 and aarch64 image (dynamic
# mains need it, static programs lose nothing).
ROOTFS_INTERP_FILES :=
ifneq ($(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user)),)
ROOTFS_INTERP_FILES += /lib/ld.so=$(USER_ARTIFACT_DIR)/ldso.elf:0755 \
                       /lib/libc.so=$(USER_ARTIFACT_DIR)/libc.so:0755 \
                       /lib/libm.so=$(USER_ARTIFACT_DIR)/libm.so:0755 \
                       /lib/libgfx.so=$(USER_ARTIFACT_DIR)/libgfx.so:0755 \
                       /lib/libwm.so=$(USER_ARTIFACT_DIR)/libwm.so:0755 \
                       /lib/libui.so=$(USER_ARTIFACT_DIR)/libui.so:0755
endif
ifeq ($(filter 1,$(OS01_SYSTEST))$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user)),1x86_64-unknown-none)
ROOTFS_FILES += /bin/aslr_b_exec=$(USER_ARTIFACT_DIR)/aslr_b_exec.elf:0755 \
                /bin/linux_smoke.elf=$(USER_ARTIFACT_DIR)/linux_smoke.elf:0755 \
                /bin/ptls_exec=$(USER_ARTIFACT_DIR)/ptls_exec.elf:0755 \
                /bin/ptls_pie=$(USER_ARTIFACT_DIR)/ptls_pie.elf:0755 \
                /bin/ptls_plain=$(USER_ARTIFACT_DIR)/ptls_plain.elf:0755 \
                /bin/dyn_link_gnuabi=$(USER_ARTIFACT_DIR)/dyn_link_gnuabi.elf:0755
endif
ifneq ($(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user))),)
ROOTFS_INTERP_FILES += /bin/dyn_exec=$(USER_ARTIFACT_DIR)/dyn_exec.elf:0755 \
                       /bin/dyn_link=$(USER_ARTIFACT_DIR)/dyn_link.elf:0755 \
                       /bin/dyn_link_export=$(USER_ARTIFACT_DIR)/dyn_link_export.elf:0755 \
                       /bin/dyn_link_missing=$(USER_ARTIFACT_DIR)/dyn_link_missing.elf:0755 \
                       /bin/dyn_link_baddyn=$(USER_ARTIFACT_DIR)/dyn_link_baddyn.elf:0755 \
                       /lib/libt2.so=$(USER_ARTIFACT_DIR)/libt2.so:0755 \
                       /lib/libbad_dyn.so=$(USER_ARTIFACT_DIR)/libbad_dyn.so:0755 \
                       /bin/dyn_libc=$(USER_ARTIFACT_DIR)/dyn_libc.elf:0755 \
                       /bin/dyn_hole=$(USER_ARTIFACT_DIR)/dyn_hole.elf:0755 \
                       /lib/libholes.so=$(USER_ARTIFACT_DIR)/libholes.so:0755 \
                       /bin/dyn_m1=$(USER_ARTIFACT_DIR)/dyn_m1.elf:0755 \
                       /lib/libm1_0.so=$(USER_ARTIFACT_DIR)/libm1_0.so:0755 \
                       /lib/libm1_1.so=$(USER_ARTIFACT_DIR)/libm1_1.so:0755 \
                       /lib/libm1_2.so=$(USER_ARTIFACT_DIR)/libm1_2.so:0755 \
                       /lib/libm1_3.so=$(USER_ARTIFACT_DIR)/libm1_3.so:0755 \
                       /lib/libm1_4.so=$(USER_ARTIFACT_DIR)/libm1_4.so:0755 \
                       /lib/libm1_5.so=$(USER_ARTIFACT_DIR)/libm1_5.so:0755 \
                       /opt/test/m1lib/libm1_6.so=$(USER_ARTIFACT_DIR)/libm1_6.so:0755 \
                       /opt/test/m1lib/libm1_7.so=$(USER_ARTIFACT_DIR)/libm1_7.so:0755 \
                       /opt/test/m1env/libm1_8.so=$(USER_ARTIFACT_DIR)/libm1_8.so:0755 \
                       /lib/libm1_9.so=$(USER_ARTIFACT_DIR)/libm1_9.so:0755 \
                       /bin/dyn_m2=$(USER_ARTIFACT_DIR)/dyn_m2.elf:0755 \
                       /lib/libm2_a.so=$(USER_ARTIFACT_DIR)/libm2_a.so:0755 \
                       /lib/libm2_b.so=$(USER_ARTIFACT_DIR)/libm2_b.so:0755 \
                       /lib/libm2_c.so=$(USER_ARTIFACT_DIR)/libm2_c.so:0755 \
                       /bin/dyn_m3=$(USER_ARTIFACT_DIR)/dyn_m3.elf:0755 \
                       /lib/libm3_dep.so=$(USER_ARTIFACT_DIR)/libm3_dep.so:0755 \
                       /lib/libm3_local.so=$(USER_ARTIFACT_DIR)/libm3_local.so:0755 \
                       /lib/libm3_global.so=$(USER_ARTIFACT_DIR)/libm3_global.so:0755 \
                       /lib/libm3_wrap.so=$(USER_ARTIFACT_DIR)/libm3_wrap.so:0755 \
                       /lib/libm3_bad.so=$(USER_ARTIFACT_DIR)/libm3_bad.so:0755 \
                       /bin/dyn_m4=$(USER_ARTIFACT_DIR)/dyn_m4.elf:0755 \
                       /lib/libm4_static.so=$(USER_ARTIFACT_DIR)/libm4_static.so:0755 \
                       /lib/libm4_dyn.so=$(USER_ARTIFACT_DIR)/libm4_dyn.so:0755
endif
ROOTFS_FILES += $(ROOTFS_INTERP_FILES)
ROOTFS_SYMLINKS := $(foreach a,[ [[ ar arch ascii ash base32 base64 basename bc bunzip2 bzcat bzip2 cal cat chmod cksum clear cmp comm cp cpio crc32 cryptpw cut dc dd diff dirname dos2unix du echo egrep env expand expr factor false fgrep find fold ftpget ftpput getopt grep gunzip gzip hd head hexdump httpd install kill killall killall5 less ln ls lzcat lzma md5sum mesg mkdir mkpasswd more mv nc netcat nl nohup od paste patch pgrep pipe_progress pkill printenv printf ps pstree pwd readlink realpath reset rev rm rmdir run-parts sed sendmail seq setsid sh sha1sum sha256sum sha3sum sha512sum sleep sort ssl_client strings sum sync tac tail tar test time timeout tr tree true truncate tsort tty ttysize uname uncompress unexpand uniq unix2dos unlink unlzma unxz uudecode uuencode vi wc wget which whoami whois xargs xxd xz xzcat yes zcat,/bin/$(a)=busybox)
# A discovered native program takes precedence over an applet symlink.
ROOTFS_SYMLINKS := $(filter-out $(foreach p,$(ROOTFS_USER_PROGRAMS),/bin/$(p)=%),$(ROOTFS_SYMLINKS))

# D05: Optional Doom assets (installed only when all 4 asset variables are provided)
ifeq ($(DOOM_ASSET_COUNT),4)
DOOM_ASSET_DIR := $(BUILD_DIR)/doom-assets
ROOTFS_FILES += /usr/share/games/doom/iwad.wad=$(DOOM_ASSET_DIR)/iwad.wad:0644 \
                /usr/share/games/doom/IWAD-LICENSE.txt=$(DOOM_ASSET_DIR)/IWAD-LICENSE.txt:0644 \
                /usr/share/games/doom/IWAD-SOURCE.txt=$(DOOM_ASSET_DIR)/IWAD-SOURCE.txt:0644
endif

# D06: Doom engine provenance & license notice (installed whenever /bin/doom is published)
ifneq ($(filter doom,$(ROOTFS_USER_PROGRAMS)),)
DOOM_NOTICE_DIR := $(BUILD_DIR)/doom-notice
DOOM_NOTICE_PATCHES := 0001-os01-no-zenity.patch 0002-os01-quit.patch \
                      0003-os01-config.patch 0004-os01-input-budget.patch \
                      0005-os01-test-observe.patch
ROOTFS_FILES += /usr/share/licenses/doom/LICENSE=$(DOOM_NOTICE_DIR)/LICENSE:0644 \
                /usr/share/doc/doom/SOURCE.txt=$(DOOM_NOTICE_DIR)/SOURCE.txt:0644 \
                /usr/share/doc/doom/PATCHES.txt=$(DOOM_NOTICE_DIR)/PATCHES.txt:0644 \
                $(foreach patch,$(DOOM_NOTICE_PATCHES),/usr/share/doc/doom/patches/$(patch)=$(DOOM_NOTICE_DIR)/patches/$(patch):0644)
endif



# SSH credentials are instance data only. The dropbear package registers
# /etc/dropbear and /root/.ssh as managed instance directories; host keys and
# authorized_keys are injected into a deployed instance, never built into the
# shared image or auto-discovered from the source tree.

# Default GUI wallpaper for the /bin/wm_shell (override with
# WM_WALLPAPER_FILE=<path>, or pass WM_WALLPAPER_FILE= to omit from rootfs).
WM_WALLPAPER_FILE ?= $(OS01_ROOT)/assets/wallpapers/default.jpg
ifneq ($(strip $(WM_WALLPAPER_FILE)),)
ROOTFS_FILES += /usr/share/wallpapers/default.jpg=$(WM_WALLPAPER_FILE):0644
endif

# Default system TrueType/OpenType fonts (override with
# OS01_FONTS_DIR=<dir>, or pass OS01_FONTS_DIR= to omit from legacy rootfs).
OS01_FONTS_DIR ?= $(OS01_ROOT)/assets/fonts
ifneq ($(strip $(OS01_FONTS_DIR)),)
ROOTFS_FILES += /usr/share/fonts/sans.ttf=$(OS01_FONTS_DIR)/sans.ttf:0644 \
                /usr/share/fonts/mono.ttf=$(OS01_FONTS_DIR)/mono.ttf:0644 \
                /usr/share/fonts/cjk.ttf=$(OS01_FONTS_DIR)/cjk.ttf:0644 \
                /usr/share/fonts/icons.ttf=$(OS01_FONTS_DIR)/icons.ttf:0644 \
                /usr/share/licenses/fonts/LICENSE=$(OS01_FONTS_DIR)/LICENSE:0644
endif

# GUI application descriptors for legacy rootfs images (mirrors the desktop
# package's /usr/share/applications/ source entries when wm_shell is present).
SHELL_DESKTOP_RECIPE := $(OS01_ROOT)/config/packages/desktop/recipe.json
SHELL_DESKTOP_APP_SOURCES := \
    $(OS01_ROOT)/user/terminal/terminal.app \
    $(OS01_ROOT)/user/monitor/pulse.app \
    $(OS01_ROOT)/user/files/files.app \
    $(OS01_ROOT)/user/packages/packages.app \
    $(OS01_ROOT)/user/settings/settings.app \
    $(OS01_ROOT)/config/applications/defaults.conf
ROOTFS_DESKTOP_APP_DEPS :=
ifeq ($(filter wm_shell,$(ROOTFS_USER_PROGRAMS)),wm_shell)
ROOTFS_DESKTOP_APP_FILES := $(shell python3 -c 'import json, sys; d = json.load(open(sys.argv[1])); [print(f["path"] + "=" + sys.argv[2] + "/" + f["from"][len("source/"):] + ":" + f["mode"]) for f in d["files"] if f["path"].startswith("/usr/share/applications/") and f["from"].startswith("source/")]' '$(SHELL_DESKTOP_RECIPE)' '$(OS01_ROOT)')
ROOTFS_FILES += $(ROOTFS_DESKTOP_APP_FILES)
ROOTFS_DESKTOP_APP_DEPS := $(SHELL_DESKTOP_RECIPE) $(SHELL_DESKTOP_APP_SOURCES)
endif

# testd GUI app-catalog sample resources staged under /opt/test.
ROOTFS_TESTD_CATALOG_DEPS :=
ifeq ($(OS01_TESTD),1)
ROOTFS_TESTD_CATALOG_DEPS := $(OS01_ROOT)/user/gui_catalog_probe/sample.app $(OS01_ROOT)/user/gui_catalog_probe/sample.argb
ROOTFS_FILES += /opt/test/sample.app=$(OS01_ROOT)/user/gui_catalog_probe/sample.app:0644 \
                /opt/test/sample.argb=$(OS01_ROOT)/user/gui_catalog_probe/sample.argb:0644
endif
