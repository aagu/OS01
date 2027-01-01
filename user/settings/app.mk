# GUI-7D: Material Design 3 System Settings migrated to libui.so (pure C11, zero float, zero libinput).
APP_SOURCES := settings_main.c settings_cli.c settings_model.c settings_ui.c
APP_SHARED_SOURCES := common/app_cli.c common/desktop_config.c common/sys_service.c
APP_CFLAGS := -I$(OS01_ROOT)/config
APP_LDLIBS := -lui -lwm -lgfx
