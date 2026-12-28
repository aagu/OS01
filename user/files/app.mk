# GUI-6F: Standalone Material Design 3 File Manager (/bin/files)
APP_SOURCES := files_main.c files_cli.c files_fs.c files_model.c \
               files_layout.c files_render.c
APP_CFLAGS  := -I.
APP_LDLIBS  := -lgui -lwm -lgfx -lm
