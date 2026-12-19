# config/rootfs.mk — version-controlled disk-image input manifest (spec:
# "Rootfs manifest"). Programs use the shared discovery list. sh.c is built
# for development, while /bin/sh remains the BusyBox applet.
# Explicit empty/layout directories for the legacy manifest path.  The
# compositor derives its own directory set from the selected packages; legacy
# manifests emit these rows so mkdisk no longer hardcodes them.
ROOTFS_DIRS := /bin /home /etc /etc/dropbear /opt /opt/test
# Flavor-aware program filter: exactly one stress program per variant.
ROOTFS_USER_PROGRAMS := $(if $(filter 1,$(ARCH6_FSSTRESS_TEST)),$(filter-out sh test_arch10_capacity usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS)),$(if $(filter 1,$(CAPACITY_TEST)),$(filter-out sh test_arch6_fsstress usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS)),$(filter-out sh test_arch10_capacity test_arch6_fsstress usb_boot_probe usb_hid_probe rp1_irq_probe,$(USER_PROGRAMS))))
ROOTFS_FILES := $(foreach p,$(ROOTFS_USER_PROGRAMS),/bin/$(p)=$(USER_ARTIFACT_DIR)/$(p).elf:0755) \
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
                       /lib/libgui.so=$(USER_ARTIFACT_DIR)/libgui.so:0755
endif
ifeq ($(filter 1,$(OS01_SYSTEST))$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user)),1x86_64-unknown-none)
ROOTFS_FILES += /bin/aslr_b_exec=$(USER_ARTIFACT_DIR)/aslr_b_exec.elf:0755 \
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
                       /lib/libholes.so=$(USER_ARTIFACT_DIR)/libholes.so:0755
endif
ROOTFS_FILES += $(ROOTFS_INTERP_FILES)
# TinyCC static C compiler & minimal static C SDK (x86_64 + aarch64).
ROOTFS_TINYCC_FILES :=
ifneq ($(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user)),)
TINYCC_STD_HEADERS := float.h stdalign.h stdarg.h stdatomic.h stdbool.h stddef.h stdnoreturn.h tgmath.h varargs.h
TINYCC_LIBC_HEADERS := $(shell find $(OS01_ROOT)/libc/include -type f | sort)
ROOTFS_TINYCC_FILES += /bin/tcc=$(USER_ARTIFACT_DIR)/tcc.elf:0755 \
                       /usr/lib/tcc/libtcc1.a=$(USER_ARTIFACT_DIR)/libtcc1.a:0644 \
                       /usr/lib/crt1.o=$(SYSROOT)/usr/lib/crt0.o:0644 \
                       /usr/lib/crti.o=$(USER_ARTIFACT_DIR)/crti.o:0644 \
                       /usr/lib/crtn.o=$(USER_ARTIFACT_DIR)/crtn.o:0644 \
                       /usr/lib/libc.a=$(SYSROOT)/usr/lib/libc.a:0644 \
                       /usr/lib/libm.a=$(SYSROOT)/usr/lib/libm.a:0644 \
                       $(foreach h,$(TINYCC_STD_HEADERS),/usr/lib/tcc/include/$(h)=$(OS01_ROOT)/thirdpart/tinycc/include/$(h):0644) \
                       $(foreach h,$(TINYCC_LIBC_HEADERS),$(patsubst $(OS01_ROOT)/libc/include/%,/usr/include/%,$(h))=$(h):0644)
endif
ROOTFS_FILES += $(ROOTFS_TINYCC_FILES)
ROOTFS_SYMLINKS := $(foreach a,[ [[ ash base32 base64 basename bc bunzip2 bzcat bzip2 cal cat chmod cksum clear cmp comm cp crc32 cut dc dd diff dirname dos2unix du echo env expand false find fold ftpget ftpput gunzip gzip hd head hexdump httpd kill killall less ln ls lzcat lzma md5sum mkdir more mv nc netcat nl nohup od paste patch printenv printf pwd readlink realpath reset rev rm rmdir seq setsid sh sha1sum sha256sum sha3sum sha512sum sleep sort strings sum sync tac tail test time timeout tr true truncate tsort tty ttysize uname unexpand uniq unix2dos unlink unlzma unxz uudecode uuencode wc wget which xargs xxd xz xzcat yes zcat,/bin/$(a)=busybox)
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
DOOM_PATCHES_MANIFEST ?= $(OS01_ROOT)/thirdpart/doomgeneric.manifest
-include $(DOOM_PATCHES_MANIFEST)
ROOTFS_FILES += /usr/share/licenses/doom/LICENSE=$(DOOM_NOTICE_DIR)/LICENSE:0644 \
                /usr/share/doc/doom/SOURCE.txt=$(DOOM_NOTICE_DIR)/SOURCE.txt:0644 \
                /usr/share/doc/doom/PATCHES.txt=$(DOOM_NOTICE_DIR)/PATCHES.txt:0644 \
                $(foreach patch,$(DOOMGENERIC_PATCHES),/usr/share/doc/doom/patches/$(patch)=$(DOOM_NOTICE_DIR)/patches/$(patch):0644)
endif



# Optional Dropbear SSH keys (never commit private keys to git; pass at build/test time,
# or auto-include local keys under config/dropbear/ when present).
DROPBEAR_LOCAL_HOST_KEY := $(OS01_ROOT)/config/dropbear/dropbear_ed25519_host_key
ifeq ($(strip $(DROPBEAR_HOST_KEY)),)
ifneq ($(wildcard $(DROPBEAR_LOCAL_HOST_KEY)),)
DROPBEAR_HOST_KEY := $(DROPBEAR_LOCAL_HOST_KEY)
endif
endif
DROPBEAR_LOCAL_AUTH_KEYS := $(OS01_ROOT)/config/dropbear/id_ed25519.pub
ifeq ($(strip $(DROPBEAR_AUTH_KEYS)),)
ifneq ($(wildcard $(DROPBEAR_LOCAL_AUTH_KEYS)),)
DROPBEAR_AUTH_KEYS := $(DROPBEAR_LOCAL_AUTH_KEYS)
endif
endif
ifneq ($(strip $(DROPBEAR_HOST_KEY)),)
ROOTFS_FILES += /etc/dropbear/dropbear_ed25519_host_key=$(DROPBEAR_HOST_KEY):0600
endif
ifneq ($(strip $(DROPBEAR_AUTH_KEYS)),)
ROOTFS_FILES += /root/.ssh/authorized_keys=$(DROPBEAR_AUTH_KEYS):0600
endif

# Default GUI wallpaper for /bin/wm (override with WM_WALLPAPER_FILE=<path>,
# or pass WM_WALLPAPER_FILE= to omit from rootfs).
WM_WALLPAPER_FILE ?= $(OS01_ROOT)/assets/wallpapers/default.jpg
ifneq ($(strip $(WM_WALLPAPER_FILE)),)
ROOTFS_FILES += /usr/share/wallpapers/default.jpg=$(WM_WALLPAPER_FILE):0644
endif
