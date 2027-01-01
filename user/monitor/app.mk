# Both frontends reuse the same collector and delta model objects.
APP_SOURCES := monitor.c collect.c model.c render.c
APP_CFLAGS := -I.
APP_LDLIBS := $(USER_RUNTIME_ARCHIVE)

APP_EXTRA_PROGRAMS := pulse
APP_pulse_SOURCES := pulse.c collect.c model.c monitor_wm_fmt.c monitor_wm_theme.c monitor_wm.c
APP_pulse_CFLAGS := -I.
APP_pulse_LDLIBS := -lui -lwm -lgfx -lm $(USER_RUNTIME_ARCHIVE)
