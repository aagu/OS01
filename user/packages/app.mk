# GUI-7D: Package Manager migrated to libui.so (pure C11, zero float, zero libinput).
APP_SOURCES := pkg_main.c pkg_cli.c pkg_parse.c pkg_proc.c pkg_model.c pkg_ui.c
APP_SHARED_SOURCES := common/app_cli.c
APP_LDLIBS := -lui -lwm -lgfx
