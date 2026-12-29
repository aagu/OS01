APP_SOURCES := test_gui_input.c
APP_CFLAGS := -I$(OS01_ROOT)/libgui/internal
APP_LDLIBS := -lgui -linput -lwm -lgfx -lm
