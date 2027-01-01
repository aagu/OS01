# GUI-7D: Standalone Material Design 3 File Manager (/bin/files) migrated to libui.so
APP_SOURCES := files_main.c files_cli.c files_fs.c files_model.c files_ui.c
APP_SHARED_SOURCES := common/app_cli.c
APP_LDLIBS  := -lui -lwm -lgfx
