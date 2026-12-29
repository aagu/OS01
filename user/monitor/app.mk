APP_SOURCES := monitor.c collect.c model.c render.c monitor_wm_fmt.c monitor_wm_theme.c monitor_wm.c
APP_CFLAGS := -I.
APP_LDLIBS := -lgui -linput -lwm -lgfx -lm $(USER_RUNTIME_ARCHIVE)
