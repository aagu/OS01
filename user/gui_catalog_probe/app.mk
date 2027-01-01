# testd / ospkg-v2 sample GUI catalog probe (loaded only for OS01_TESTD or OS01_SYSTEST)
APP_SOURCES := gui_catalog_probe.c
APP_LDLIBS := -lwm -lgfx
APP_EXTRA_PROGRAMS := shell_probe
APP_shell_probe_SOURCES := shell_probe.c
APP_shell_probe_CFLAGS :=
APP_shell_probe_LDFLAGS :=
APP_shell_probe_LDLIBS :=
APP_shell_probe_EXTRA_OBJS :=
