APP_SOURCES := main.c
APP_SHARED_SOURCES := diskfmt/fat32_fmt.c diskfmt/cli_common.c
APP_CFLAGS := -I$(OS01_ROOT)/user/diskfmt
APP_LDLIBS := $(USER_RUNTIME_ARCHIVE)
