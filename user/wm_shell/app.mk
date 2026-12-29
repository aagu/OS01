# GUI-6D: Three-form-factor Material 3 wm_shell (pure C11, zero float, zero LVGL).
APP_SOURCES := wm_shell.c shell_cli.c shell_apps.c shell_layout.c \
               shell_state.c shell_render.c shell_wm_bridge.c
APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c
APP_CFLAGS := -I$(OS01_ROOT)/config
APP_CFLAGS += -DOS01_BUILD_PROFILE=\"$(PROFILE)\"
APP_LDLIBS := -lgui -linput -lwm -lgfx -lui_theme -lm
