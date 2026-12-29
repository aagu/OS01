# GUI-6F: Standalone Material Design 3 File Manager (/bin/files)
APP_SOURCES := files_main.c files_cli.c files_fs.c files_model.c \
               files_layout.c files_render.c
APP_LDLIBS  := -lgui -linput -lwm -lgfx -lm
