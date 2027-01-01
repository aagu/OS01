# GUI-7D: Three-form-factor Material 3 wm_shell migrated to libui.so (pure C11, zero float, zero libinput).
APP_SOURCES := wm_shell.c shell_cli.c shell_apps.c app_catalog.c shell_layout.c \
               shell_state.c shell_ui_render.c shell_wm_bridge.c
APP_SHARED_SOURCES := common/app_cli.c common/desktop_config.c common/sys_service.c
APP_CFLAGS := -I$(OS01_ROOT)/config
APP_CFLAGS += -DOS01_BUILD_PROFILE=\"$(PROFILE)\"
APP_LDLIBS := -lui -lwm -lgfx
