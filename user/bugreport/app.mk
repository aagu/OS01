APP_SOURCES := main.c config.c collect.c tar.c http.c
APP_CFLAGS := -I.
APP_LDLIBS := $(USER_RUNTIME_ARCHIVE)
