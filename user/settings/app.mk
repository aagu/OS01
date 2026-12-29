# GUI-6G: Material Design 3 System Settings & Service Bridge (pure C11, zero float).
APP_SOURCES := settings_main.c settings_cli.c settings_model.c \
               settings_layout.c settings_render.c
APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c
APP_CFLAGS := -I$(OS01_ROOT)/config
APP_LDLIBS := -lgui -linput -lwm -lgfx
