# Shared LVGL C source discovery for both target (libgui/Makefile) and host
# (hosttests/mk/gui.mk) builds.
#
# Prunes unconditionally disabled LVGL subtrees (display/input drivers,
# third-party decoders/libraries other than the built-in bin_decoder,
# debugging tools, non-SW GPU draw backends, unused OSAL/stdlib backends,
# and unused optional modules/property tables) so neither target nor host
# builds waste compiler invocations on empty translation units.
#
# Sorted with LC_ALL=C to pin collation to byte order across filesystems
# and machines (fixes cross-machine link-order drift).
lvgl_find_c_sources = $(shell find $(1) \
	\( -path '$(1)/drivers' \
	   -o -path '$(1)/debugging' \
	   -o -path '$(1)/others' \
	   -o -path '$(1)/draw/dma2d' \
	   -o -path '$(1)/draw/espressif' \
	   -o -path '$(1)/draw/eve' \
	   -o -path '$(1)/draw/nanovg' \
	   -o -path '$(1)/draw/nema_gfx' \
	   -o -path '$(1)/draw/nxp' \
	   -o -path '$(1)/draw/opengles' \
	   -o -path '$(1)/draw/renesas' \
	   -o -path '$(1)/draw/sdl' \
	   -o -path '$(1)/draw/snapshot' \
	   -o -path '$(1)/draw/vg_lite' \
	   -o \( -path '$(1)/libs/*' ! -path '$(1)/libs/bin_decoder' ! -path '$(1)/libs/bin_decoder/*' \) \
	   -o -path '$(1)/stdlib/micropython' \
	   -o -path '$(1)/stdlib/rtthread' \
	   -o -path '$(1)/stdlib/uefi' \
	   -o -path '$(1)/widgets/property' \
	\) -prune \
	-o -path '$(1)/osal/*' ! -name 'lv_os.c' ! -name 'lv_os_none.c' \
	-o -name '*.c' -print | LC_ALL=C sort)
